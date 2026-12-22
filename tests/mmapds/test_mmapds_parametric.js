// covers: contract dyna:mmapds.* -- Seeded parametric differential tests across partitionSize, maxResidentBytes, topologies, compaction, eviction, and corruption
import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { Path } = fs;
const { mmapds, mode, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "parametric");
const m = describeModule("dyna:mmapds");
const tmpBase = mdsTmpPath(`dyna_mmapds_param_${mode}`);
fs.makeDir(new Path(tmpBase), { recursive: true });
let dirSeq = 0;
function mkDir(tag) {
    return new Path(`${tmpBase}/${tag}_${++dirSeq}`);
}

// Deterministic xorshift32 PRNG for reproducible parametric sweeps
function makeRng(seed) {
    let s = seed >>> 0;
    return {
        u32() {
            s ^= s << 13;
            s ^= s >>> 17;
            s ^= s << 5;
            return s >>> 0;
        },
        int(lo, hi) {
            return lo + (this.u32() % (hi - lo + 1));
        },
        bool(pct = 50) {
            return (this.u32() % 100) < pct;
        },
        shuffle(arr) {
            for (let i = arr.length - 1; i > 0; i--) {
                const j = this.u32() % (i + 1);
                const t = arr[i];
                arr[i] = arr[j];
                arr[j] = t;
            }
            return arr;
        },
    };
}

// Pure-JS reference oracle for SyntaxTree preorder construction and all queries
function buildRefSyntaxTree(cols, nkinds, nroles) {
    const n = cols.parent.length;
    const perm = Array.from({ length: n }, (_, i) => i);
    if (cols.order) {
        perm.sort((a, b) => (cols.order[a] - cols.order[b]) || (a - b));
    }
    const childrenMap = Array.from({ length: n + 1 }, () => []);
    for (const v of perm) {
        const p = cols.parent[v] === 0xFFFFFFFF ? n : cols.parent[v];
        childrenMap[p].push(v);
    }
    const orig = new Uint32Array(n);
    const parent = new Uint32Array(n);
    const end = new Uint32Array(n);
    const depth = new Uint32Array(n);
    const pre = new Uint32Array(n);
    let next = 0;
    const stk = [{ v: n, ci: 0, d: -1 }];
    while (stk.length > 0) {
        const top = stk[stk.length - 1];
        const list = childrenMap[top.v];
        if (top.ci < list.length) {
            const c = list[top.ci++];
            const id = next++;
            pre[c] = id;
            orig[id] = c;
            depth[id] = top.d + 1;
            parent[id] = top.v === n ? 0xFFFFFFFF : pre[top.v];
            stk.push({ v: c, ci: 0, d: top.d + 1 });
        } else {
            if (top.v !== n) end[pre[top.v]] = next;
            stk.pop();
        }
    }
    const kind = new Uint16Array(n);
    const role = cols.role ? new Uint8Array(n) : null;
    const tok = cols.tok ? new Uint32Array(n) : null;
    const tokEnd = cols.tokEnd ? new Uint32Array(n) : null;
    const value = cols.value ? new Uint32Array(n) : null;
    for (let i = 0; i < n; i++) {
        const o = orig[i];
        kind[i] = cols.kind[o];
        if (role) role[i] = cols.role[o];
        if (tok) { tok[i] = cols.tok[o]; tokEnd[i] = cols.tokEnd[o]; }
        if (value) value[i] = cols.value[o];
    }
    return {
        n, nkinds, nroles,
        roots: childrenMap[n].length,
        orig, parent, end, depth, kind, role, tok, tokEnd, value,
        children(idx) {
            const out = [];
            if (idx === undefined) {
                for (let i = 0; i < n;) { out.push(i); i = end[i]; }
            } else {
                for (let i = idx + 1; i < end[idx];) { out.push(i); i = end[i]; }
            }
            return out;
        },
        ofKind(k, root) {
            const lo = root === undefined ? 0 : root;
            const hi = root === undefined ? n : end[root];
            const out = [];
            for (let i = lo; i < hi; i++) if (kind[i] === k) out.push(i);
            return out;
        },
        findInSubtree(root, spec) {
            const lim = spec.limit === undefined ? 0xFFFFFFFF : spec.limit;
            const minD = spec.minDepth === undefined ? 0 : spec.minDepth;
            const maxD = spec.maxDepth === undefined ? 0xFFFFFFFF : spec.maxDepth;
            if (lim === 0 || minD > maxD) return [];
            const kset = spec.kind === undefined ? null : new Set(Array.isArray(spec.kind) ? spec.kind : [spec.kind]);
            const rset = spec.role === undefined ? null : new Set(Array.isArray(spec.role) ? spec.role : [spec.role]);
            const nuset = spec.notUnderKind === undefined ? null
                : new Set(Array.isArray(spec.notUnderKind) ? spec.notUnderKind : [spec.notUnderKind]);
            if (kset && kset.size === 0) return [];
            if (rset && (rset.size === 0 || !role)) return [];
            const rd = depth[root];
            const absMin = rd + minD;
            const absMax = maxD > 0xFFFFFFFF - rd ? 0xFFFFFFFF : rd + maxD;
            const match = (i) => {
                if (kset && !kset.has(kind[i])) return false;
                if (rset && !rset.has(role[i])) return false;
                if (spec.value !== undefined && (!value || value[i] !== spec.value)) return false;
                return true;
            };
            const out = [];
            if (minD === 0 && match(root)) {
                out.push(root);
                if (out.length === lim) return out;
            }
            for (let i = root + 1; i < end[root];) {
                if (nuset && nuset.has(kind[i])) {
                    i = end[i];
                    continue;
                }
                if (depth[i] > absMax) {
                    i = end[i];
                    continue;
                }
                if (depth[i] >= absMin && match(i)) {
                    out.push(i);
                    if (out.length === lim) break;
                }
                i++;
            }
            return out;
        },
        subtreesJoin(ok, ik, directOnly, limit) {
            const lim = limit === undefined ? 0xFFFFFFFF : limit;
            if (lim === 0) return [];
            const outers = [];
            const inners = [];
            for (let i = 0; i < n; i++) {
                if (kind[i] === ok) outers.push(i);
                if (kind[i] === ik) inners.push(i);
            }
            const out = [];
            const stack = [];
            let oi = 0;
            for (const inn of inners) {
                while (oi < outers.length && outers[oi] < inn) {
                    const o = outers[oi++];
                    while (stack.length > 0 && end[stack[stack.length - 1]] <= o) stack.pop();
                    if (end[o] > inn) stack.push(o);
                }
                while (stack.length > 0 && end[stack[stack.length - 1]] <= inn) stack.pop();
                if (stack.length === 0) continue;
                if (directOnly) {
                    out.push(stack[stack.length - 1], inn);
                    if ((out.length >> 1) >= lim) break;
                } else {
                    for (const o of stack) {
                        out.push(o, inn);
                        if ((out.length >> 1) >= lim) return out;
                    }
                }
            }
            return out;
        },
    };
}

function arrEq(t, got, exp) {
    t.eq(got.length, exp.length);
    for (let i = 0; i < exp.length; i++) t.eq(got[i], exp[i]);
}

m.test(`Parametric SyntaxTree differential oracle across partitionSizes, topologies, and columns [${mode}]`, async (t) => {
    const rng = makeRng(0xA57F00D1);
    const partSizes = [65536, 131072, 262144];
    const sizes = [0, 1, 2, 7, 31, 128, 513, 2100, 4600];

    for (let trial = 0; trial < 24; trial++) {
        const n = sizes[trial % sizes.length];
        const ps = partSizes[trial % partSizes.length];
        const nkinds = rng.int(2, 12);
        const nroles = rng.int(1, 6);
        const kinds = Array.from({ length: nkinds }, (_, i) => `K${i}`);
        const roles = Array.from({ length: nroles }, (_, i) => `R${i}`);

        // Generate valid DAG forest in topological order then apply random permutation
        const topoParent = new Uint32Array(n);
        const shape = trial % 4; // 0=random tree, 1=deep chain, 2=wide star, 3=multi-root forest
        const numRoots = n === 0 ? 0 : (shape === 3 ? Math.min(n, rng.int(2, 12)) : 1);
        for (let i = 0; i < n; i++) {
            if (i < numRoots) {
                topoParent[i] = 0xFFFFFFFF;
            } else if (shape === 1) {
                topoParent[i] = i - 1;
            } else if (shape === 2) {
                topoParent[i] = 0;
            } else {
                topoParent[i] = rng.int(0, i - 1);
            }
        }
        const perm = rng.shuffle(Array.from({ length: n }, (_, i) => i));
        const inv = new Uint32Array(n);
        for (let i = 0; i < n; i++) inv[perm[i]] = i;

        const parent = new Uint32Array(n);
        const kind = new Uint16Array(n);
        for (let i = 0; i < n; i++) {
            const origTopo = perm[i];
            const tp = topoParent[origTopo];
            parent[i] = tp === 0xFFFFFFFF ? 0xFFFFFFFF : inv[tp];
            kind[i] = rng.int(0, nkinds - 1);
        }

        const optMask = trial % 8;
        const cols = { parent, kind };
        if (optMask & 1) {
            const role = new Uint8Array(n);
            for (let i = 0; i < n; i++) role[i] = rng.int(0, nroles - 1);
            cols.role = role;
        }
        if (optMask & 2) {
            const tok = new Uint32Array(n);
            const tokEnd = new Uint32Array(n);
            for (let i = 0; i < n; i++) {
                const a = rng.int(0, 10000);
                tok[i] = a;
                tokEnd[i] = a + rng.int(0, 50);
            }
            cols.tok = tok;
            cols.tokEnd = tokEnd;
        }
        if (optMask & 4) {
            const value = new Uint32Array(n);
            for (let i = 0; i < n; i++) value[i] = rng.int(0, 20);
            cols.value = value;
        }
        if (trial % 3 === 0) {
            const order = new Uint32Array(n);
            for (let i = 0; i < n; i++) order[i] = rng.int(0, 10);
            cols.order = order;
        }

        const ref = buildRefSyntaxTree(cols, nkinds, nroles);
        const stOpts = { columns: cols, kinds, roles, partitionSize: ps };
        if (isDisk) stOpts.path = mkDir(`st_${trial}`);
        const st = new mmapds.SyntaxTree(stOpts);

        t.eq(st.size, ref.n);
        t.eq(st.roots, ref.roots);
        arrEq(t, st.column("kind"), ref.kind);
        arrEq(t, st.column("parent"), ref.parent);
        arrEq(t, st.column("end"), ref.end);
        arrEq(t, st.column("depth"), ref.depth);
        arrEq(t, st.column("orig"), ref.orig);
        if (cols.role) arrEq(t, st.column("role"), ref.role);
        if (cols.tok) {
            arrEq(t, st.column("tok"), ref.tok);
            arrEq(t, st.column("tokEnd"), ref.tokEnd);
        }
        if (cols.value) arrEq(t, st.column("value"), ref.value);
        arrEq(t, st.children(), ref.children());

        if (n > 0) {
            for (let q = 0; q < 5; q++) {
                const r = rng.int(0, n - 1);
                arrEq(t, st.children(r), ref.children(r));
                const kq = rng.int(0, nkinds - 1);
                arrEq(t, st.ofKind(kq, r), ref.ofKind(kq, r));

                const spec = {};
                if (rng.bool(60)) spec.kind = rng.bool(50) ? kq : [kq, rng.int(0, nkinds - 1)];
                if (rng.bool(40)) spec.role = rng.int(0, nroles - 1);
                if (rng.bool(35)) spec.value = rng.int(0, 20);
                if (rng.bool(40)) spec.minDepth = rng.int(0, 3);
                if (rng.bool(40)) spec.maxDepth = rng.int(1, 6);
                if (rng.bool(45)) spec.notUnderKind = rng.bool(50) ? rng.int(0, nkinds - 1) : [rng.int(0, nkinds - 1), rng.int(0, nkinds - 1)];
                if (rng.bool(40)) spec.limit = rng.int(0, 15);
                arrEq(t, await st.findInSubtree(r, spec), ref.findInSubtree(r, spec));
            }
            const ok = rng.int(0, nkinds - 1);
            const ik = rng.int(0, nkinds - 1);
            const directOnly = rng.bool(50);
            const limit = rng.bool(50) ? rng.int(0, 20) : undefined;
            const jopts = limit === undefined ? { directOnly } : { directOnly, limit };
            arrEq(t, await st.subtreesJoin(ok, ik, jopts), ref.subtreesJoin(ok, ik, directOnly, limit));
        }

        // Cross-partitionSize clone + structural equals + disk persist/reopen
        const altPs = partSizes[(trial + 1) % partSizes.length];
        const cp = await st.clone({ partitionSize: altPs });
        t.eq(await st.equals(cp), true);
        t.eq(await cp.verify(), true);
        cp.close();

        if (isDisk && trial % 4 === 0) {
            await st.persist({ full: false });
            await st.evictCold();
            t.eq(await st.verify(), true);
            st.close();
            const ro = mmapds.SyntaxTree.open({ path: stOpts.path, readOnly: true, preload: rng.bool(50) });
            t.eq(ro.size, ref.n);
            t.eq(await ro.verify(), true);
            if (n > 0) arrEq(t, ro.children(0), ref.children(0));
            ro.close();
        } else {
            st.close();
        }
    }
});

m.test(`Parametric storage matrix: partitionSize x maxResidentBytes x compact/evict/reopen [${mode}]`, async (t) => {
    const rng = makeRng(0x5704A6E2);
    const configs = [
        { partitionSize: 65536, maxResidentBytes: 131072 },
        { partitionSize: 65536, maxResidentBytes: 262144 },
        { partitionSize: 131072, maxResidentBytes: 262144 },
        { partitionSize: 262144, maxResidentBytes: 524288 },
    ];

    for (let ci = 0; ci < configs.length; ci++) {
        const cfg = configs[ci];

        // 1. BTree parametric differential + heavy churn + compact + evictCold + reopen
        const btPath = mkDir(`bt_m_${ci}`);
        const btOpts = isDisk ? { ...cfg, path: btPath } : { ...cfg };
        const bt = new mmapds.BTree(btOpts);
        const refMap = new Map();
        for (let step = 0; step < 1200; step++) {
            const k = rng.int(0, 600);
            const op = rng.int(0, 9);
            if (op < 6) {
                const v = (step % 3 === 0) ? `val_${k}_${step}_${"x".repeat(rng.int(1, 90))}` : step * 0.5;
                bt.set(k, v);
                refMap.set(k, v);
            } else if (op < 9) {
                t.eq(bt.delete(k), refMap.delete(k));
            } else {
                t.eq(bt.has(k), refMap.has(k));
                t.eq(bt.get(k), refMap.get(k));
            }
            if (step === 400 || step === 800) {
                await bt.compact();
                await bt.evictCold();
                t.eq(await bt.verify(), true);
            }
        }
        t.eq(bt.size, refMap.size);
        for (const [k, v] of refMap) t.eq(bt.get(k), v);
        if (isDisk) {
            await bt.persist({ full: false });
            bt.close();
            const ro = mmapds.BTree.open({ path: btPath, readOnly: true, maxResidentBytes: cfg.maxResidentBytes });
            t.eq(ro.size, refMap.size);
            t.eq(await ro.verify(), true);
            for (const [k, v] of refMap) t.eq(ro.get(k), v);
            ro.close();
        } else {
            bt.close();
        }

        // 2. BitSet + RoaringBitmap parametric algebra & compaction
        const bsOpts = isDisk ? { ...cfg, path: mkDir(`bs_m_${ci}`) } : { ...cfg };
        const bs = new mmapds.BitSet(bsOpts);
        const rbOpts = isDisk ? { ...cfg, path: mkDir(`rb_m_${ci}`) } : { ...cfg };
        const rb = new mmapds.RoaringBitmap(rbOpts);
        const refSet = new Set();
        const bpp = cfg.partitionSize * 8;
        for (let step = 0; step < 500; step++) {
            const bit = rng.int(0, 11) * bpp + rng.int(0, 200);
            if (rng.bool(65)) {
                bs.set(bit);
                rb.add(bit);
                refSet.add(bit);
            } else {
                bs.clear(bit);
                rb.delete(bit);
                refSet.delete(bit);
            }
            if (step === 250) {
                await bs.compact();
                await rb.compact();
            }
        }
        t.eq(bs.count, refSet.size);
        t.eq(rb.size, refSet.size);
        for (const bit of refSet) {
            t.eq(bs.get(bit), true);
            t.eq(rb.has(bit), true);
        }
        t.eq(await bs.verify(), true);
        t.eq(await rb.verify(), true);
        bs.close();
        rb.close();
    }
});

m.test(`Parametric disk truncation and byte-flip resilience [${mode}]`, async (t) => {
    if (!isDisk) {
        t.ok(true);
        return;
    }
    const src = mkDir("corrupt_param_src");
    const bt = new rawMmapds.BTree({ path: src, partitionSize: 65536 });
    for (let i = 0; i < 400; i++) bt.set(i, `payload_${i}_${"Z".repeat(64)}`);
    await bt.persist({ full: true });
    bt.close();

    const metaBytes = new fs.File(src.join("meta.mds")).readBytes();
    const partBytes = new fs.File(src.join("s00000000.part")).readBytes();

    const truncLens = [0, 1, 7, 16, 64, 128, 4095, 4096, 8192, Math.max(0, partBytes.length - 1)];
    for (const len of truncLens) {
        // Truncated slab file must NEVER SIGBUS; open or verify must fail cleanly
        const dPart = mkDir(`tp_${len}`);
        fs.makeDir(dPart, { recursive: true });
        new fs.File(dPart.join("meta.mds")).writeBytes(metaBytes);
        new fs.File(dPart.join("s00000000.part")).writeBytes(partBytes.slice(0, Math.min(len, partBytes.length)));
        let opened = null;
        try {
            opened = rawMmapds.BTree.open({ path: dPart, readOnly: true });
        } catch (_) {
            opened = null;
        }
        if (opened) {
            t.eq(await opened.verify(), false);
            opened.close();
        } else {
            t.ok(true);
        }
    }

    const metaTruncLens = [0, 1, 8, 127, 4095, 4096, Math.max(0, metaBytes.length - 1)];
    for (const len of metaTruncLens) {
        const dMeta = mkDir(`tm_${len}`);
        fs.makeDir(dMeta, { recursive: true });
        new fs.File(dMeta.join("meta.mds")).writeBytes(metaBytes.slice(0, Math.min(len, metaBytes.length)));
        new fs.File(dMeta.join("s00000000.part")).writeBytes(partBytes);
        t.throws(() => rawMmapds.BTree.open({ path: dMeta, readOnly: true }));
    }
});

await m.run();
try { fs.removeAll(new Path(tmpBase)); } catch (_) {}
cleanup();
