// covers: contract dyna:mmapds.* -- atheist fuzz for KDTree, BKDTree, RStarTree, Trie, PatriciaTrie,
// SuffixArray, InvertedIndex, Graph, CSRGraph, ConsistentHash, TopK, and SyntaxTree.
// Atheist differential fuzzing for all 12 spatial, search, graph, hashing, streaming, and AST structures.
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as rawMmapds from "dyna:mmapds";
import * as F from "dyna:file";
import { initMmapdsMode } from "./mode_helper.js";

const { Path } = F;
const { mmapds: M, mode, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "atheist_spatial_search_graph");

const t = suite(`mmapds-atheist-spatial-search-graph (${mode})`);
const tmpRoot = F.makeTempDir(`dyna-mds-ath-ssg-${mode}-`);
t.after(() => {
    restorePermsRecursive(tmpRoot);
    F.removeAll(tmpRoot);
    cleanup();
});

function makeRng(seed) {
    let s = seed >>> 0;
    return {
        u32() {
            s = (s + 0x6D2B79F5) >>> 0;
            let z = Math.imul(s ^ (s >>> 15), 1 | s);
            z = (z + Math.imul(z ^ (z >>> 7), 61 | z)) ^ z;
            return (z ^ (z >>> 14)) >>> 0;
        },
        int(n) { return this.u32() % n; },
        f64() { return this.u32() / 4294967296; },
        pick(arr) { return arr[this.int(arr.length)]; },
    };
}

function chmodRecursive(root, dirMode, fileMode) {
    const ents = F.readDir(root);
    for (const ent of ents) {
        if (ent.name === "." || ent.name === "..") continue;
        const full = root + "/" + ent.name;
        if (ent.isDir) { chmodRecursive(full, dirMode, fileMode); F.chmod(full, dirMode); }
        else F.chmod(full, fileMode);
    }
    F.chmod(root, dirMode);
}

function restorePermsRecursive(root) {
    try { F.chmod(root, 0o755); } catch (_) {}
    let ents = [];
    try { ents = F.readDir(root); } catch (_) { return; }
    for (const ent of ents) {
        if (ent.name === "." || ent.name === "..") continue;
        const full = root + "/" + ent.name;
        if (ent.isDir) restorePermsRecursive(full);
        else { try { F.chmod(full, 0o644); } catch (_) {} }
    }
}

let seqPath = 0;
function diskOpt(tag, ps, extra = {}) {
    const o = { partitionSize: ps, ...extra };
    if (isDisk) o.path = new Path(`${tmpRoot}/${tag}_${seqPath++}`);
    return o;
}

async function reopenRo(Cls, opts, checkFn, a, label) {
    if (!isDisk || !opts.path) return null;
    const rw = Cls.open({ path: opts.path });
    a.eq(await rw.verify(), true, `${label}: rw verify`);
    await checkFn(rw, `${label}:rw`);
    rw.close();
    const pStr = opts.path.toString();
    chmodRecursive(pStr, 0o555, 0o444);
    try {
        const ro = Cls.open({ path: opts.path, readOnly: true });
        a.eq(await ro.verify(), true, `${label}: ro verify`);
        await checkFn(ro, `${label}:ro`);
        ro.close();
    } finally {
        restorePermsRecursive(pStr);
    }
    return Cls.open({ path: opts.path });
}

// ---------------------------------------------------------------------------
// 1. KDTree + BKDTree (all 4 types: f64, i64, ip, latlon) + RStarTree vs brute-force oracles
// ---------------------------------------------------------------------------
t.test("KDTree + BKDTree (f64/i64/ip/latlon) + RStarTree atheist differential oracles", async (a) => {
    const rng = makeRng(0xFA570001);

    // 1a. KDTree across dims 1, 3, 6 + duplicate/collinear points
    for (const dims of [1, 3, 6]) {
        const n = sanScale(400, 150);
        const pts = new Float64Array(n * dims);
        for (let i = 0; i < n; i++) {
            for (let d = 0; d < dims; d++) {
                // Inject duplicate clusters on first 20 points
                pts[i * dims + d] = (i < 20) ? ((i % 4) * 10.0) : (rng.f64() * 200 - 100);
            }
        }
        const kdOpts = diskOpt(`kd${dims}`, 65536, { points: pts, dims });
        let kd = new rawMmapds.KDTree(kdOpts);
        const checkKd = async (inst, tag) => {
            a.eq(inst.size, n, `${tag}: size`);
            a.eq(inst.dims, dims, `${tag}: dims`);
            for (let q = 0; q < 15; q++) {
                const qv = Array.from({ length: dims }, () => rng.f64() * 200 - 100);
                const dists = [];
                for (let i = 0; i < n; i++) {
                    let s = 0;
                    for (let d = 0; d < dims; d++) { const df = pts[i * dims + d] - qv[d]; s += df * df; }
                    dists.push([Math.sqrt(s), i]);
                }
                dists.sort((x, y) => (x[0] - y[0]) || (x[1] - y[1]));
                const nn = inst.nearest(qv);
                let nnD = 0;
                for (let d = 0; d < dims; d++) { const df = pts[nn * dims + d] - qv[d]; nnD += df * df; }
                a.ok(Math.abs(Math.sqrt(nnD) - dists[0][0]) < 1e-9, `${tag}: nearest dist`);

                const k = 7;
                const kn = await inst.knn(qv, k);
                a.eq(kn.indices.length, k, `${tag}: knn len`);
                for (let j = 0; j < k; j++) {
                    a.ok(Math.abs(kn.distances[j] - dists[j][0]) < 1e-9, `${tag}: knn[${j}] dist`);
                }
                const rad = 45.0;
                const rr = await inst.radius(qv, rad);
                const expR = dists.filter(([dd]) => dd <= rad + 1e-12);
                a.eq(rr.indices.length, expR.length, `${tag}: radius len`);
            }
            // Box query
            const lo = Array.from({ length: dims }, () => -30);
            const hi = Array.from({ length: dims }, () => 40);
            const gotBox = Array.from(await inst.box(lo, hi)).sort((x, y) => x - y);
            const expBox = [];
            for (let i = 0; i < n; i++) {
                let inside = true;
                for (let d = 0; d < dims; d++) {
                    const v = pts[i * dims + d];
                    if (v < lo[d] || v > hi[d]) { inside = false; break; }
                }
                if (inside) expBox.push(i);
            }
            a.eq(gotBox.length, expBox.length, `${tag}: box len`);
            for (let i = 0; i < expBox.length; i++) a.eq(gotBox[i], expBox[i], `${tag}: box[${i}]`);
        };
        await checkKd(kd, `kd-d=${dims}`);
        if (isDisk && dims === 3) {
            await kd.persist();
            kd.close();
            kd = await reopenRo(rawMmapds.KDTree, kdOpts, checkKd, a, `kd3`);
        }
        kd.close();
    }

    // 1b. BKDTree ALL 4 types (f64, i64, ip, latlon)
    {
        const n = sanScale(400, 150);
        // f64 2D
        const pts = new Float64Array(n * 2);
        const docs = new Uint32Array(n);
        for (let i = 0; i < n; i++) {
            pts[i * 2] = rng.f64() * 100 - 50;
            pts[i * 2 + 1] = rng.f64() * 100 - 50;
            docs[i] = i * 3 + 1;
        }
        const bkdF = new M.BKDTree({ values: pts, type: "f64", dims: 2, docIds: docs, leafSize: 16, partitionSize: 65536 });
        for (let q = 0; q < 15; q++) {
            const lo = [rng.f64() * 60 - 50, rng.f64() * 60 - 50];
            const hi = [lo[0] + 35, lo[1] + 35];
            const got = await bkdF.range(lo, hi);
            const cnt = await bkdF.rangeCount(lo, hi);
            const exp = [];
            for (let i = 0; i < n; i++) {
                if (pts[i * 2] >= lo[0] && pts[i * 2] <= hi[0] && pts[i * 2 + 1] >= lo[1] && pts[i * 2 + 1] <= hi[1]) {
                    exp.push(docs[i]);
                }
            }
            exp.sort((x, y) => x - y);
            a.eq(cnt, exp.length, `bkd f64 rangeCount`);
            a.eq(got.length, exp.length, `bkd f64 range len`);
            for (let i = 0; i < exp.length; i++) a.eq(got[i], exp[i], `bkd f64 range[${i}]`);
        }
        bkdF.close();

        // i64 BigInt boundaries
        const i64Vals = [-(1n << 62n), -1000n, -1n, 0n, 1n, 42n, 1000n, (1n << 62n) - 1n];
        const bkdI = new M.BKDTree({ values: i64Vals, type: "i64", partitionSize: 65536 });
        const gotI = await bkdI.range(-1000n, 1000n);
        a.eq(Array.from(gotI).join(","), "1,2,3,4,5,6", "bkd i64 boundary range");
        bkdI.close();

        // ip (IPv4 + IPv6 + cidr)
        const ips = ["10.0.0.1", "10.0.0.254", "10.0.1.5", "192.168.1.1", "2001:db8::1", "2001:db8:1::1"];
        const bkdIp = new M.BKDTree({ values: ips, type: "ip", partitionSize: 65536 });
        a.eq(Array.from(await bkdIp.cidr("10.0.0.0/24")).join(","), "0,1", "bkd ip v4 /24");
        a.eq(Array.from(await bkdIp.cidr("2001:db8::/32")).join(","), "4,5", "bkd ip v6 /32");
        bkdIp.close();

        // latlon (box + distance)
        const ll = [[37.7749, -122.4194], [37.7849, -122.4094], [34.0522, -118.2437], [-33.8688, 151.2093]];
        const bkdLL = new M.BKDTree({ values: ll, type: "latlon", partitionSize: 65536 });
        a.eq(Array.from(await bkdLL.box(37.0, 38.0, -123.0, -122.0)).join(","), "0,1", "bkd latlon box");
        a.eq(Array.from(await bkdLL.distance(37.7749, -122.4194, 5000)).join(","), "0,1", "bkd latlon dist 5km");
        bkdLL.close();

        // Multi-valued duplicate docIds across ALL 3 dedup/sort tiers (<=64 insertion, <=512 heap, >512 radix)
        for (const [mPts, uniqDocs, stride] of [[40, 12, 1], [240, 75, 17], [900, 250, 0x010203]]) {
            const mp = new Float64Array(mPts);
            const md = new Uint32Array(mPts);
            for (let i = 0; i < mPts; i++) {
                mp[i] = (i % 100) * 0.5;
                md[i] = ((i % uniqDocs) * stride) >>> 0;
            }
            const bkdDup = new M.BKDTree({ values: mp, type: "f64", dims: 1, docIds: md, leafSize: 16, partitionSize: 65536 });
            const gotAll = await bkdDup.range(-1.0, 100.0);
            const expSet = Array.from(new Set(md)).sort((x, y) => x - y);
            a.eq(gotAll.length, expSet.length, `bkd dedup tier n=${mPts} len`);
            for (let i = 0; i < expSet.length; i++) a.eq(gotAll[i], expSet[i], `bkd dedup n=${mPts}[${i}]`);
            bkdDup.close();
        }
    }

    // 1c. RStarTree (2D + 3D, insert/remove/reinsert storms, degenerate point boxes, compact, reopen)
    for (const dims of [2, 3]) {
        const rsOpts = diskOpt(`rstar${dims}`, 65536, { dims });
        let rs = new rawMmapds.RStarTree(rsOpts);
        const live = new Map();
        const ops = sanScale(260, 110);
        let nextId = 1;

        for (let i = 0; i < ops; i++) {
            if (live.size === 0 || rng.int(100) < 70) {
                const lo = [], hi = [];
                for (let d = 0; d < dims; d++) {
                    const a0 = rng.f64() * 100 - 50;
                    const w = (i % 7 === 0) ? 0 : rng.f64() * 10; // point box every 7th!
                    lo.push(a0);
                    hi.push(a0 + w);
                }
                const id = nextId++;
                rs.insert(lo, hi, id);
                live.set(id, { lo, hi });
            } else {
                const id = rng.pick(Array.from(live.keys()));
                const { lo, hi } = live.get(id);
                a.eq(rs.remove(lo, hi, id), true, `rstar d=${dims} remove(${id})`);
                live.delete(id);
            }
        }
        const checkRs = async (inst, tag) => {
            a.eq(inst.size, live.size, `${tag}: size`);
            for (let q = 0; q < 15; q++) {
                const qlo = [], qhi = [];
                for (let d = 0; d < dims; d++) { const x = rng.f64() * 80 - 50; qlo.push(x); qhi.push(x + 25); }
                const got = Array.from(await inst.search(qlo, qhi)).sort((x, y) => x - y);
                const exp = [];
                for (const [id, { lo, hi }] of live) {
                    let hit = true;
                    for (let d = 0; d < dims; d++) if (hi[d] < qlo[d] || lo[d] > qhi[d]) { hit = false; break; }
                    if (hit) exp.push(id);
                }
                exp.sort((x, y) => x - y);
                a.eq(got.length, exp.length, `${tag}: search len`);
                for (let i = 0; i < exp.length; i++) a.eq(got[i], exp[i], `${tag}: search[${i}]`);

                // nearest(point, 5)
                const pt = Array.from({ length: dims }, () => rng.f64() * 100 - 50);
                const near = await inst.nearest(pt, 5);
                const expN = [];
                for (const [id, { lo, hi }] of live) {
                    let d2 = 0;
                    for (let d = 0; d < dims; d++) {
                        const dx = pt[d] < lo[d] ? (lo[d] - pt[d]) : (pt[d] > hi[d] ? (pt[d] - hi[d]) : 0);
                        d2 += dx * dx;
                    }
                    expN.push([Math.sqrt(d2), id]);
                }
                expN.sort((x, y) => (x[0] - y[0]) || (x[1] - y[1]));
                const k = Math.min(5, expN.length);
                a.eq(near.length, k, `${tag}: nearest len`);
                for (let j = 0; j < k; j++) {
                    a.ok(Math.abs(near[j].distance - expN[j][0]) < 1e-9, `${tag}: nearest[${j}] dist`);
                }
            }
        };
        await rs.compact();
        await checkRs(rs, `rstar-d=${dims}`);
        if (isDisk && dims === 2) {
            await rs.persist();
            rs.close();
            rs = await reopenRo(rawMmapds.RStarTree, rsOpts, checkRs, a, "rstar2");
        }
        rs.close();
    }
});

// ---------------------------------------------------------------------------
// 2. Trie + PatriciaTrie (string + bytes + CIDR) + SuffixArray + InvertedIndex
// ---------------------------------------------------------------------------
t.test("Trie + PatriciaTrie (str/bytes/CIDR) + SuffixArray + InvertedIndex differential oracles", async (a) => {
    const rng = makeRng(0xFA570002);

    // 2a. Trie + PatriciaTrie (string) differential vs JS Map/Set
    {
        const trOpts = diskOpt("trie", 65536);
        const ptOpts = diskOpt("ptrie", 65536);
        let tr = new rawMmapds.Trie(trOpts);
        let pt = new rawMmapds.PatriciaTrie({ ...ptOpts, keys: "string" });
        const map = new Map();
        const pool = ["", "a", "ab", "abc", "abd", "b", "ba", "bar", "baz", "🚀", "🚀🔥",
            ...Array.from({ length: 120 }, (_, i) => `p${i % 9}/${i % 5}/k${i}`)];
        const ops = sanScale(450, 180);
        for (let i = 0; i < ops; i++) {
            const k = rng.pick(pool);
            if (rng.int(100) < 68) {
                tr.insert(k); pt.set(k, i); map.set(k, i);
            } else {
                const exp = map.delete(k);
                a.eq(tr.delete(k), exp, `trie del`);
                a.eq(pt.delete(k), exp, `ptrie del`);
            }
        }
        const checkTr = async (trI, ptI, tag) => {
            a.eq(trI.size, map.size, `${tag}: tr.size`);
            a.eq(ptI.size, map.size, `${tag}: pt.size`);
            for (const k of pool) {
                a.eq(trI.has(k), map.has(k), `${tag}: tr.has`);
                a.eq(ptI.has(k), map.has(k), `${tag}: pt.has`);
                a.eq(ptI.get(k), map.get(k), `${tag}: pt.get`);
            }
            for (const pfx of ["", "a", "ab", "ba", "p3/", "missing"]) {
                const exp = Array.from(map.keys()).filter((k) => k.startsWith(pfx)).sort();
                a.eq(trI.hasPrefix(pfx), exp.length > 0, `${tag}: hasPrefix(${pfx})`);
                const gotT = (await trI.keysWithPrefix(pfx)).sort();
                const gotP = (await ptI.withPrefix(pfx)).map(([k]) => k).sort();
                a.eq(gotT.join("|"), exp.join("|"), `${tag}: tr.keysWithPrefix(${pfx})`);
                a.eq(gotP.join("|"), exp.join("|"), `${tag}: pt.withPrefix(${pfx})`);
            }
            for (const probe of ["abcdef", "barista", "p2/1/k10/extra", "zzz"]) {
                let best = "";
                let hasBest = false;
                for (const k of map.keys()) {
                    if (probe.startsWith(k) && (!hasBest || k.length > best.length)) { best = k; hasBest = true; }
                }
                a.eq(trI.longestPrefix(probe), best, `${tag}: tr.longestPrefix(${probe})`);
                const pBest = ptI.longestPrefix(probe);
                if (!hasBest) a.eq(pBest, undefined, `${tag}: pt.longestPrefix undef`);
                else a.eq(pBest[0], best, `${tag}: pt.longestPrefix key`);
            }
        };
        await checkTr(tr, pt, "tr-pt");
        if (isDisk) {
            await tr.persist(); await pt.persist();
            tr.close(); pt.close();
            tr = await reopenRo(rawMmapds.Trie, trOpts, async (inst, l) => a.eq(inst.size, map.size, l), a, "trie");
            pt = await reopenRo(rawMmapds.PatriciaTrie, ptOpts, async (inst, l) => a.eq(inst.size, map.size, l), a, "ptrie");
            await checkTr(tr, pt, "tr-pt:reopen");
        }
        tr.close(); pt.close();

        // PatriciaTrie bytes mode (with embedded NUL bytes) + CIDR LPM
        const ptB = new M.PatriciaTrie({ keys: "bytes", partitionSize: 65536 });
        const b1 = new Uint8Array([0, 1, 0, 2]);
        const b2 = new Uint8Array([0, 1, 0, 2, 3]);
        ptB.set(b1, "v1").set(b2, "v2");
        a.eq(ptB.get(b1), "v1", "ptB get b1");
        a.eq(ptB.longestPrefix(new Uint8Array([0, 1, 0, 2, 3, 99]))[1], "v2", "ptB lpm");
        ptB.addCIDR("0.0.0.0/0", "default").addCIDR("10.0.0.0/8", "corp").addCIDR("10.1.2.0/24", "dmz");
        a.eq(ptB.matchIP("10.1.2.99"), "dmz", "cidr /24");
        a.eq(ptB.matchIP("10.9.9.9"), "corp", "cidr /8");
        a.eq(ptB.matchIP("8.8.8.8"), "default", "cidr /0");
        a.eq(ptB.deleteCIDR("10.1.2.0/24"), true, "cidr del");
        a.eq(ptB.matchIP("10.1.2.99"), "corp", "cidr fallback /8");
        ptB.close();
    }

    // 2b. SuffixArray differential vs brute-force suffix sort on adversarial strings + bytes
    {
        const cases = [
            "", "a", "aaaaaaaaaaaa", "banana", "mississippi",
            "abaababaabaababaababa", // Fibonacci high-LCP
            "hello\0world\0hello",
            "🚀a🚀b🚀a🚀",
        ];
        for (const text of cases) {
            const sa = new M.SuffixArray({ text, partitionSize: 65536 });
            const arr = await sa.array();
            const lcp = await sa.lcp();
            const n = Array.from(text).length;
            a.eq(sa.length, text.length, `sa len(${JSON.stringify(text)})`);
            a.eq(arr.length, n, `sa arr len (codepoints)`);
            // Brute-force UTF-8/UTF-16 byte-order check on ASCII cases
            if (/^[\x00-\x7f]*$/.test(text)) {
                const exp = Array.from({ length: n }, (_, i) => i).sort((i, j) => {
                    const si = text.slice(i), sj = text.slice(j);
                    return si < sj ? -1 : si > sj ? 1 : 0;
                });
                a.eq(Array.from(arr).join(","), exp.join(","), `sa exact order(${JSON.stringify(text)})`);
                for (let i = 1; i < n; i++) {
                    const s1 = text.slice(exp[i - 1]), s2 = text.slice(exp[i]);
                    let k = 0;
                    while (k < s1.length && k < s2.length && s1[k] === s2[k]) k++;
                    a.eq(lcp[i], k, `sa lcp[${i}]`);
                }
            }
            for (const pat of ["a", "aa", "aba", "hello", "🚀", "zzz"]) {
                const expPos = [];
                if (pat.length > 0) {
                    let idx = text.indexOf(pat);
                    while (idx !== -1) { expPos.push(idx); idx = text.indexOf(pat, idx + 1); }
                }
                if (pat.length > 0) {
                    a.eq(sa.count(pat), expPos.length, `sa.count(${pat})`);
                    const gotPos = Array.from(await sa.find(pat)).sort((x, y) => x - y);
                    a.eq(gotPos.join(","), expPos.join(","), `sa.find(${pat})`);
                }
            }
            a.eq(await sa.verify(), true, `sa verify`);
            sa.close();
        }
    }

    // 2c. InvertedIndex differential oracle (add, overwrite same docId, remove, AND/OR/prefix search, suggest)
    {
        const invOpts = diskOpt("inv", 65536, { stopWords: ["the", "and"] });
        let inv = new rawMmapds.InvertedIndex(invOpts);
        const docs = new Map();
        const vocab = ["alpha", "alpine", "beta", "gamma", "delta", "epsilon", "the", "and", "delta9"];
        const nDocs = sanScale(180, 70);
        for (let i = 0; i < nDocs; i++) {
            const id = i % 100; // intentionally overwrites existing docIds!
            const txt = `${rng.pick(vocab)} ${rng.pick(vocab)} ${rng.pick(vocab)} term${i % 15}`;
            inv.add(id, txt);
            docs.set(id, txt.toLowerCase().split(/\s+/).filter((w) => w !== "the" && w !== "and"));
            if (i % 7 === 0) {
                const rem = rng.int(100);
                a.eq(inv.remove(rem), docs.delete(rem), `inv remove(${rem})`);
            }
        }
        const checkInv = async (inst, tag) => {
            a.eq(inst.size, docs.size, `${tag}: size`);
            for (const [id, toks] of docs) {
                a.eq(inst.has(id), true, `${tag}: has(${id})`);
                a.eq(inst.docLength(id), toks.length, `${tag}: docLength(${id})`);
            }
            // AND / OR / prefix search exact doc-set parity
            for (const [q, modeS, pfx] of [["alpha beta", "and", false], ["alpha beta", "or", false], ["alp", "and", true]]) {
                const qts = q.split(" ");
                const expIds = new Set();
                for (const [id, toks] of docs) {
                    const hit = (qt) => toks.some((w) => (pfx ? w.startsWith(qt) : w === qt));
                    const ok = modeS === "and" ? qts.every(hit) : qts.some(hit);
                    if (ok) expIds.add(id);
                }
                const got = await inst.search(q, { mode: modeS, prefix: pfx, limit: 1000 });
                a.eq(got.length, expIds.size, `${tag}: search(${q},${modeS},${pfx}) count`);
                for (const [gid, score] of got) {
                    a.eq(expIds.has(gid), true, `${tag}: search hit ${gid} valid`);
                    a.ok(score > 0 && Number.isFinite(score), `${tag}: score finite > 0`);
                }
            }
            const sug = await inst.suggest("alp", 10);
            a.ok(sug.every(([term, df]) => term.startsWith("alp") && df > 0), `${tag}: suggest valid`);
        };
        await checkInv(inv, "inv");
        if (isDisk) {
            await inv.persist();
            inv.close();
            inv = await reopenRo(rawMmapds.InvertedIndex, invOpts, checkInv, a, "inv");
        }
        inv.close();
    }
});

// ---------------------------------------------------------------------------
// 3. Graph + CSRGraph + ConsistentHash + TopK + SyntaxTree differential oracles
// ---------------------------------------------------------------------------
t.test("Graph + CSRGraph + ConsistentHash + TopK + SyntaxTree atheist differential oracles", async (a) => {
    const rng = makeRng(0xFA570003);

    // 3a. Graph + CSRGraph differential vs JS BFS / Dijkstra / SCC / Topo / MaxFlow / Bridges
    {
        const V = 24;
        const gOpts = diskOpt("graph", 65536, { directed: true, weighted: true });
        let g = new rawMmapds.Graph(gOpts);
        const edges = [];
        const adj = Array.from({ length: V }, () => []);
        // Build a graph with cycles, strongly connected components, unreachable nodes, self-loop
        for (let i = 0; i < V; i++) g.addNode();
        const addE = (u, v, w) => {
            g.addEdge(u, v, w);
            edges.push([u, v, w]);
            adj[u].push([v, w]);
        };
        // Component 1: cycle 0->1->2->0 + branches to 3..10
        addE(0, 1, 2); addE(1, 2, 3); addE(2, 0, 1); addE(1, 3, 5); addE(2, 3, 1);
        addE(3, 4, 2); addE(4, 5, 4); addE(3, 5, 10); addE(5, 5, 1); // self-loop!
        // Component 2: DAG 10->11->12, 10->12
        addE(10, 11, 1); addE(11, 12, 2); addE(10, 12, 6);
        // Component 3: isolated nodes 13..23 with random positive edges
        for (let i = 13; i < 20; i++) addE(i, i + 1, 1 + rng.int(5));

        const csr = new M.CSRGraph({ nodes: V, edges, directed: true, partitionSize: 65536 });
        // JS BFS + Dijkstra from 0
        const bfsExp = new Int32Array(V).fill(-1);
        const q = [0]; bfsExp[0] = 0;
        for (let qi = 0; qi < q.length; qi++) {
            const u = q[qi];
            for (const [v] of adj[u]) if (bfsExp[v] === -1) { bfsExp[v] = bfsExp[u] + 1; q.push(v); }
        }
        const dijExp = new Float64Array(V).fill(Infinity);
        dijExp[0] = 0;
        const vis = new Uint8Array(V);
        for (let it = 0; it < V; it++) {
            let u = -1;
            for (let i = 0; i < V; i++) if (!vis[i] && (u === -1 || dijExp[i] < dijExp[u])) u = i;
            if (u === -1 || !Number.isFinite(dijExp[u])) break;
            vis[u] = 1;
            for (const [v, w] of adj[u]) if (dijExp[u] + w < dijExp[v]) dijExp[v] = dijExp[u] + w;
        }

        const checkG = async (gI, tag) => {
            a.eq(gI.nodeCount, V, `${tag}: nodeCount`);
            a.eq(gI.edgeCount, edges.length, `${tag}: edgeCount`);
            const gb = await gI.bfs(0);
            const cb = await csr.bfs(0);
            // Graph.bfs returns visited vertex order; CSRGraph.bfs returns distances array
            const expReach = [];
            for (let i = 0; i < V; i++) {
                a.eq(cb[i], bfsExp[i], `${tag}: csr.bfs[${i}]`);
                if (bfsExp[i] >= 0) expReach.push(i);
            }
            a.eq(Array.from(gb).sort((x, y) => x - y).join(","), expReach.join(","), `${tag}: g.bfs reachable set`);
            const gd = await gI.shortestPathTree(0);
            const cd = await csr.dijkstra(0);
            for (let i = 0; i < V; i++) {
                a.eq(gd.dist[i], dijExp[i], `${tag}: g.dij[${i}]`);
                a.eq(cd.dist[i], dijExp[i], `${tag}: csr.dij[${i}]`);
            }
            const sp = await gI.shortestPath(0, 5);
            a.eq(sp.dist, dijExp[5], `${tag}: shortestPath 0->5`);
            const scc = await gI.stronglyConnectedComponents();
            // 0, 1, 2 must share same SCC label
            a.eq(scc.labels[0], scc.labels[1], `${tag}: scc 0==1`);
            a.eq(scc.labels[1], scc.labels[2], `${tag}: scc 1==2`);
            a.ok(scc.labels[0] !== scc.labels[3], `${tag}: scc 0!=3`);
            const mf = await gI.maxFlow(0, 5);
            a.ok(mf.value > 0 && Number.isFinite(mf.value), `${tag}: maxFlow`);
            const pr = await gI.pageRank();
            let prSum = 0;
            for (let i = 0; i < V; i++) prSum += pr[i];
            a.ok(Math.abs(prSum - 1.0) < 1e-3, `${tag}: pageRank sums to 1`);
            const dom = await gI.dominators(0);
            a.eq(dom[0], -1, `${tag}: dom[0]=-1 (entry has no idom)`);
            a.eq(dom[1], 0, `${tag}: dom[1]=0`);
        };
        await checkG(g, "graph");
        if (isDisk) {
            await g.persist();
            g.close();
            g = await reopenRo(rawMmapds.Graph, gOpts, checkG, a, "graph");
        }
        g.close(); csr.close();

        // Undirected graph: bridges, articulationPoints, triangles, coreNumbers, louvain
        const ug = new M.Graph({ directed: false, weighted: false, partitionSize: 65536 });
        // Two triangles (0-1-2) and (3-4-5) joined by bridge (2-3)
        ug.addEdge(0, 1).addEdge(1, 2).addEdge(2, 0);
        ug.addEdge(2, 3);
        ug.addEdge(3, 4).addEdge(4, 5).addEdge(5, 3);
        const tri = await ug.triangles();
        a.eq(tri.total, 2, "undirected 2 triangles");
        const br = await ug.bridges();
        a.eq(br.length, 2, "1 bridge = 2 endpoints [2,3]");
        const ap = Array.from(await ug.articulationPoints()).sort((x, y) => x - y);
        a.eq(ap.join(","), "2,3", "articulation points 2 and 3");
        const core = await ug.coreNumbers();
        for (let i = 0; i < 6; i++) a.eq(core[i], 2, `core[${i}]==2`);
        const lv = await ug.louvain({ seed: 42 });
        a.ok(lv.count >= 1 && lv.communities.length === 6, "louvain communities");
        ug.close();
    }

    // 3b. ConsistentHash + TopK
    {
        const ch = new M.ConsistentHash({ replicas: 32, seed: 99n, partitionSize: 65536 });
        for (let i = 0; i < 10; i++) ch.addNode(`srv-${i}`, 1 + (i % 3));
        a.eq(ch.size, 10, "ch.size");
        const gotN = ch.getN("user:42", 5);
        a.eq(gotN.length, 5, "ch.getN len");
        a.eq(new Set(gotN).size, 5, "ch.getN all distinct");
        const ks = Array.from({ length: 200 }, (_, i) => `k_${i}`);
        const many = await ch.getMany(ks);
        a.eq(many.length, 200, "ch.getMany len");
        a.eq(ch.removeNode("srv-5"), true, "ch.removeNode");
        a.eq(ch.hasNode("srv-5"), false, "ch.hasNode false");
        // ConsistentHash.jump determinism + bounds
        for (let b = 1; b <= 64; b += 7) {
            const j1 = rawMmapds.ConsistentHash.jump("alpha", b);
            const j2 = rawMmapds.ConsistentHash.jump("alpha", b);
            a.eq(j1, j2, `jump deterministic b=${b}`);
            a.ok(j1 >= 0 && j1 < b, `jump bounds b=${b}`);
        }
        a.eq(await ch.verify(), true, "ch verify");
        ch.close();

        // TopK heavy-hitter + Space-Saving error bound + merge
        const tk1 = new M.TopK({ k: 10, partitionSize: 65536 });
        const tk2 = new M.TopK({ k: 10, partitionSize: 131072 });
        const truth = new Map();
        const total = sanScale(2000, 600);
        for (let i = 0; i < total; i++) {
            const k = (i % 5 === 0) ? "hot_A" : ((i % 7 === 0) ? "hot_B" : `tail_${i % 80}`);
            if ((i & 1) === 0) tk1.add(k, 1); else tk2.add(k, 1);
            truth.set(k, (truth.get(k) || 0) + 1);
        }
        tk1.merge(tk2);
        a.eq(tk1.total, total, "topk total after merge");
        const list = tk1.list();
        a.eq(list[0][0], "hot_A", "topk #1 is hot_A");
        a.eq(list[1][0], "hot_B", "topk #2 is hot_B");
        for (const [k, cnt, err] of list) {
            const tr = truth.get(k) || 0;
            a.ok(cnt >= tr && cnt - err <= tr, `topk Space-Saving bound for ${k}: [${cnt - err}, ${cnt}] contains ${tr}`);
        }
        a.eq(await tk1.verify(), true, "topk verify");
        tk1.close(); tk2.close();
    }

    // 3c. SyntaxTree deep + wide multi-root forest differential vs JS tree oracle
    {
        const N = sanScale(450, 180);
        const NONE = 0xFFFFFFFF;
        const parent = new Uint32Array(N);
        const kind = new Uint16Array(N);
        const role = new Uint8Array(N);
        const tok = new Uint32Array(N);
        const tokEnd = new Uint32Array(N);
        const value = new Uint32Array(N);
        const kinds = ["Root", "Fn", "Block", "Stmt", "Expr", "Ident"];
        const roles = ["none", "name", "body", "arg"];
        // Build 3 roots: deep chain (0..60), wide fanout (61..160), random tree (161..N-1)
        for (let i = 0; i < N; i++) {
            if (i === 0 || i === 61 || i === 161) parent[i] = NONE;
            else if (i <= 60) parent[i] = i - 1;
            else if (i <= 160) parent[i] = 61;
            else parent[i] = 161 + rng.int(i - 161);
            kind[i] = i === 0 || i === 61 || i === 161 ? 0 : (1 + rng.int(5));
            role[i] = rng.int(4);
            tok[i] = i * 2;
            tokEnd[i] = i * 2 + 1;
            value[i] = i % 11;
        }
        const stOpts = diskOpt("ast", 65536, { columns: { parent, kind, role, tok, tokEnd, value }, kinds, roles });
        let ast = new rawMmapds.SyntaxTree(stOpts);
        const checkAst = async (inst, tag) => {
            a.eq(inst.size, N, `${tag}: size`);
            a.eq(inst.roots, 3, `${tag}: 3 roots`);
            // Check every node's parent/depth/subtree span/isAncestor consistency
            for (let i = 0; i < N; i += Math.max(1, Math.floor(N / 40))) {
                const p = inst.parent(i);
                if (p >= 0 && p !== NONE) {
                    a.eq(inst.isAncestor(p, i), true, `${tag}: parent isAncestor`);
                    a.eq(inst.depth(i), inst.depth(p) + 1, `${tag}: depth`);
                    a.ok(i >= p && inst.end(i) <= inst.end(p), `${tag}: preorder span`);
                }
            }
            // findInSubtree vs brute-force over root 0's subtree
            const root0 = 0;
            const end0 = inst.end(root0);
            const found = await inst.findInSubtree(root0, { kind: "Expr", minDepth: 2, maxDepth: 20 });
            const exp = [];
            for (let i = root0; i < end0; i++) {
                if (inst.kindName(i) === "Expr" && inst.depth(i) >= 2 && inst.depth(i) <= 20) exp.push(i);
            }
            a.eq(Array.from(found).join(","), exp.join(","), `${tag}: findInSubtree exact`);
            // subtreesJoin(Fn, Expr, directOnly=false) vs brute-force (compare sorted pair sets)
            const pairs = await inst.subtreesJoin("Fn", "Expr", { directOnly: false });
            const gotPairs = [];
            for (let k = 0; k < pairs.length; k += 2) gotPairs.push(`${pairs[k]}:${pairs[k + 1]}`);
            gotPairs.sort();
            const expPairs = [];
            for (let o = 0; o < N; o++) {
                if (inst.kindName(o) !== "Fn") continue;
                const oe = inst.end(o);
                for (let x = o + 1; x < oe; x++) {
                    if (inst.kindName(x) === "Expr") expPairs.push(`${o}:${x}`);
                }
            }
            expPairs.sort();
            a.eq(gotPairs.join(","), expPairs.join(","), `${tag}: subtreesJoin exact`);
        };
        await checkAst(ast, "ast");
        const cloned = await ast.clone({ partitionSize: 65536 });
        a.eq(await ast.equals(cloned), true, "ast clone equals");
        cloned.close();
        if (isDisk) {
            await ast.persist();
            ast.close();
            ast = await reopenRo(rawMmapds.SyntaxTree, stOpts, checkAst, a, "ast");
        }
        ast.close();
    }
});

await t.run();
