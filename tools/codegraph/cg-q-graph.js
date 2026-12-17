// library: imported by tools/codegraph/cg-lib.js (the graph queries of tools/codegraph/cg-queries.tsv, accelerated with dyna:graph)
import { Graph } from "dyna:graph";
import { RoaringBitmap } from "dyna:structures";
import { qs } from "./cg-lib.js";

function isfn(S, s) { return S.cols.Kind.get(s) === "function"; }
function istest(F, f) { return F.cols.isTest.get(f) === "true"; }
function srel(F, f) { return (F.cols.path.get(f) || "").slice(4); }

function buildGraphFromAdj(adj) {
    const id2idx = new Map();
    const src = [];
    const dst = [];
    const getIdx = (id) => {
        let idx = id2idx.get(id);
        if (idx === undefined) { idx = id2idx.size; id2idx.set(id, idx); }
        return idx;
    };
    for (const [u, list] of adj) {
        const ui = getIdx(u);
        for (const v of list) {
            src.push(ui);
            dst.push(getIdx(v));
        }
    }
    const g = src.length > 0
        ? Graph.fromEdges(new Int32Array(src), new Int32Array(dst), { directed: true, nodes: id2idx.size })
        : new Graph({ directed: true });
    return { g, id2idx };
}

function buildModuleGraph(ctx) {
    ctx.deriveModcalls();
    const M = ctx.tables.Module;
    const id2idx = new Map();
    const ids = M ? M.ids : [];
    for (let i = 0; i < ids.length; i++) id2idx.set(ids[i], i);
    const src = [], dst = [];
    for (const [a, set] of ctx.MODCALL) {
        const ia = id2idx.get(a);
        if (ia === undefined) continue;
        for (const b of set) {
            const ib = id2idx.get(b);
            if (ib !== undefined) { src.push(ia); dst.push(ib); }
        }
    }
    const g = src.length > 0
        ? Graph.fromEdges(new Int32Array(src), new Int32Array(dst), { directed: true, nodes: ids.length })
        : null;
    return { g, ids, id2idx };
}

function modCount(M, A, m) {
    const set = A.get(m);
    if (!set) return 0;
    const cgid = M.cols.cgid;
    let n = 0;
    for (const x of set) if (Number(cgid.get(x)) > 0) n++;
    return n;
}

function getIncByGraph(ctx) {
    const F = ctx.tables.File;
    if (ctx.useStore && F) {
        const g0 = ctx.loadStoreGraph("inc");
        if (g0) {
            const id2idx = new Map();
            for (let i = 0; i < F.ids.length; i++) id2idx.set(F.ids[i], i);
            return { g: g0.transpose(), id2idx, idx2id: F.ids };
        }
    }
    const { g, id2idx } = buildGraphFromAdj(ctx.INCBY);
    const idx2id = new Array(id2idx.size);
    for (const [id, idx] of id2idx) idx2id[idx] = id;
    return { g, id2idx, idx2id };
}

export const QUERIES = {
    "mM6"(ctx) {
        const F = ctx.tables.File;
        if (!F || ctx.INCBY.size === 0) return;
        const { g, id2idx } = getIncByGraph(ctx);
        for (const h of ctx.INCBY.keys()) {
            const nb = g.neighborhood(id2idx.get(h), 4);
            const n = nb.nodes.length - 1;
            const md = n > 0 ? nb.dist[1] : "NULL";
            ctx.r3(qs(srel(F, h)), n, md);
        }
    },

    "qQ29"(ctx) {
        const S = ctx.tables.Symbol;
        if (!S) return;
        const sID = S.cols.ID, sName = S.cols.Name;
        for (const [a, list] of ctx.CALLEE) {
            const ida = Number(sID.get(a));
            for (let i = 0; i < list.length; i++) {
                const b = list[i];
                if (!(ida < Number(sID.get(b)))) continue;
                const blist = ctx.CALLEE.get(b);
                if (!blist) continue;
                for (let j = 0; j < blist.length; j++) {
                    if (blist[j] === a) { ctx.r2(qs(sName.get(a)), qs(sName.get(b))); break; }
                }
            }
        }
    },

    "qQ31"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol;
        if (!F || !S) return;
        for (const [h, incList] of ctx.INCBY) {
            const X = new Set(incList);
            const by = X.size;
            let hasfn = false, called = false;
            const syms = ctx.DEF.get(h);
            if (syms) {
                for (let i = 0; i < syms.length; i++) {
                    const s = syms[i];
                    if (isfn(S, s)) hasfn = true;
                    if (ctx.CALLER.has(s)) called = true;
                }
            }
            if (hasfn && !called) ctx.r2(qs(srel(F, h)), by);
        }
    },

    async "qQ32"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol;
        if (!F || !S) return;
        const sName = S.cols.Name;
        const storeCalls = ctx.loadStoreGraph("calls");
        let g = null, nNodes = 0;
        const id2idx = new Map();
        const getIdx = (id) => {
            let idx = id2idx.get(id);
            if (idx === undefined) { idx = id2idx.size; id2idx.set(id, idx); }
            return idx;
        };
        if (storeCalls) {
            for (let i = 0; i < S.ids.length; i++) id2idx.set(S.ids[i], i);
            g = storeCalls.transpose();
            nNodes = S.ids.length;
        }
        const ST = [];
        const NM = [];
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                if (!isfn(S, s)) continue;
                let relevant = false;
                const callers = ctx.CALLER.get(s);
                if (callers) for (let j = 0; j < callers.length; j++) if (callers[j] !== s) { relevant = true; break; }
                if (!relevant) {
                    const callees = ctx.CALLEE.get(s);
                    if (callees) for (let j = 0; j < callees.length; j++) if (callees[j] !== s) { relevant = true; break; }
                }
                if (!relevant) continue;
                ST.push(getIdx(s));
                NM.push(qs(sName.get(s)));
            }
        }
        if (!g) {
            const src = [], dst = [];
            for (const [x, callers] of ctx.CALLER) {
                const xi = getIdx(x);
                for (let j = 0; j < callers.length; j++) {
                    src.push(xi);
                    dst.push(getIdx(callers[j]));
                }
            }
            nNodes = id2idx.size;
            if (src.length === 0) {
                for (let i = 0; i < ST.length; i++) ctx.r2(NM[i], 0);
                return;
            }
            g = Graph.fromEdges(new Int32Array(src), new Int32Array(dst), { directed: true, nodes: nNodes });
        }
        const { dag, componentOf: labels } = g.condensation();
        const count = dag.nodeCount;
        const bm = new Array(count);
        for (let c = 0; c < count; c++) bm[c] = new RoaringBitmap();
        for (let v = 0; v < nNodes; v++) bm[labels[v]].add(v);
        const nbBuf = new Int32Array(count);
        for (let c = count - 1; c >= 0; c--) {
            const deg = dag.neighborsInto(c, nbBuf);
            if (deg === 0) continue;
            const bmc = bm[c];
            for (let j = 0; j < deg; j++) bmc.or(bm[nbBuf[j]]);
        }
        for (let i = 0; i < ST.length; i++) {
            ctx.r2(NM[i], bm[labels[ST[i]]].size - 1);
        }
    },

    "qQ36"(ctx) {
        const S = ctx.tables.Symbol;
        if (!S) return;
        const sStat = S.cols.IsStatic, sGen = S.cols.IsGenerated, sFan = S.cols.FanIn, sFid = S.cols.FileID, sName = S.cols.Name;
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            if (!isfn(S, s) || Number(sStat.get(s)) !== 0 || Number(sGen.get(s)) !== 0 || Number(sFan.get(s)) <= 0) continue;
            const FIDS = new Set();
            const callers = ctx.CALLER.get(s);
            if (callers) for (let i = 0; i < callers.length; i++) FIDS.add(sFid.get(callers[i]));
            if (FIDS.size <= 1) ctx.r2(qs(sName.get(s)), FIDS.size);
        }
    },

    "qQ39"(ctx) {
        const F = ctx.tables.File;
        if (!F || ctx.INC.size === 0 || ctx.INCBY.size === 0) return;
        const fExt = F.cols.ext;
        const { g: incByG, id2idx, idx2id } = getIncByGraph(ctx);

        const LENS = new Set();
        for (const [a, aOut] of ctx.INC) {
            if (LENS.size === 7) break;
            if (fExt.get(a) !== "h" || !ctx.INCBY.has(a)) continue;
            const nb = incByG.neighborhood(id2idx.get(a), 8);
            const BACK = new Map();
            for (let i = 0; i < nb.nodes.length; i++) BACK.set(idx2id[nb.nodes[i]], nb.dist[i]);
            let canReach = false;
            for (let i = 0; i < aOut.length; i++) if (BACK.has(aOut[i])) { canReach = true; break; }
            if (!canReach) continue;

            const USED = new Set();
            const walk = (x, len) => {
                const list = ctx.INC.get(x);
                if (!list) return;
                for (let i = 0; i < list.length; i++) {
                    if (LENS.size === 7) return;
                    const y = list[i];
                    const e = x + "\0" + i;
                    if (USED.has(e)) continue;
                    const nlen = len + 1;
                    if (y === a && nlen >= 2) LENS.add(nlen);
                    const bd = BACK.get(y);
                    if (nlen < 8 && bd !== undefined && nlen + bd <= 8 && ctx.INC.has(y)) {
                        USED.add(e);
                        walk(y, nlen);
                        USED.delete(e);
                    }
                }
            };
            walk(a, 0);
        }
        for (let l = 2; l <= 8; l++) if (LENS.has(l)) ctx.r1(l);
    },

    "dynModuleCycles"(ctx) {
        const M = ctx.tables.Module;
        if (!M) return;
        const { g, ids } = buildModuleGraph(ctx);
        if (!g) return;
        const { componentOf: labels } = g.condensation();
        const cgid = M.cols.cgid, mName = M.cols.name;
        for (let i = 0; i < ids.length; i++) {
            const a = ids[i];
            const ca = Number(cgid.get(a));
            if (ca <= 0) continue;
            const la = labels[i];
            for (let j = 0; j < ids.length; j++) {
                const b = ids[j];
                if (ca < Number(cgid.get(b)) && labels[j] === la) {
                    ctx.r1(qs(mName.get(a) + " <-> " + mName.get(b)));
                }
            }
        }
    },

    "qQ72"(ctx) {
        const M = ctx.tables.Module;
        if (!M) return;
        const { g, ids } = buildModuleGraph(ctx);
        if (!g) return;
        const n = ids.length;
        const D = new Map();
        for (let i = 0; i < n; i++) {
            const nb = g.neighborhood(i, 4);
            for (let k = 1; k < nb.nodes.length; k++) {
                D.set(i * n + nb.nodes[k], nb.dist[k]);
            }
        }
        const cgid = M.cols.cgid, mName = M.cols.name;
        for (let i = 0; i < n; i++) {
            const a = ids[i];
            const ca = Number(cgid.get(a));
            if (ca <= 0) continue;
            for (let j = 0; j < n; j++) {
                const b = ids[j];
                if (!(ca < Number(cgid.get(b)))) continue;
                const dab = D.get(i * n + j);
                const dba = D.get(j * n + i);
                if (dab !== undefined && dba !== undefined) {
                    ctx.r4(qs(mName.get(a)), qs(mName.get(b)), dab, dba);
                }
            }
        }
    },

    "dynInstability"(ctx) {
        ctx.deriveModcalls();
        const M = ctx.tables.Module;
        if (!M) return;
        const cgid = M.cols.cgid, mName = M.cols.name;
        for (let k = 0; k < M.ids.length; k++) {
            const m = M.ids[k];
            if (Number(cgid.get(m)) > 0) {
                ctx.r3(qs(mName.get(m)), modCount(M, ctx.MODCALLBY, m), modCount(M, ctx.MODCALL, m));
            }
        }
    },

    "dynFeatureEnvy"(ctx) {
        const S = ctx.tables.Symbol, M = ctx.tables.Module;
        if (!S || !M) return;
        const mCgid = M.cols.cgid, mName = M.cols.name;
        for (let i = 0; i < M.ids.length; i++) ctx.MODBY.set(Number(mCgid.get(M.ids[i])), M.ids[i]);
        const sMod = S.cols.ModuleID, sName = S.cols.Name;
        const OWN = new Map(), CROSS = new Map();
        for (let i = 0; i < ctx.NCALLS; i++) {
            const s = ctx.CS[i];
            if (!isfn(S, s) || Number(sMod.get(s)) <= 0) continue;
            if (ctx.CSM[i] === 1) OWN.set(s, (OWN.get(s) || 0) + 1);
            else if (ctx.CSM[i] === 0) {
                const key = s + "\0" + Number(sMod.get(ctx.CT[i]));
                CROSS.set(key, (CROSS.get(key) || 0) + 1);
            }
        }
        for (const [key, n] of CROSS) {
            const sep = key.indexOf("\0");
            const s = key.slice(0, sep);
            const mid = Number(key.slice(sep + 1));
            const own = OWN.get(s) || 0;
            const mod = ctx.MODBY.get(mid);
            if (mid > 0 && n >= 4 && n >= 2 * own + 2 && mod !== undefined) {
                ctx.r4(qs(sName.get(s)), qs(mName.get(mod)), n, own);
            }
        }
    },

    "dynHiddenCoupling"(ctx) {
        const S = ctx.tables.Symbol;
        if (!S) return;
        const sMod = S.cols.ModuleID, sID = S.cols.ID, sName = S.cols.Name;
        const KEY = new Map();
        for (const callers of ctx.CALLER.values()) {
            for (let i = 0; i < callers.length; i++) {
                const b = callers[i];
                if (Number(sMod.get(b)) > 0) KEY.set(b, Number(sID.get(b)));
            }
        }
        const ORD = Array.from(KEY.keys());
        ORD.sort((a, b) => KEY.get(a) - KEY.get(b));
        const n = ORD.length;
        const MD = new Int32Array(n);
        const NM = new Array(n);
        const AB = new Int32Array(n);
        const AE = new Int32Array(n);
        const CIDX = new Map();
        const AC = [];
        const DEG = [];
        let nc = 0;
        for (let k = 0; k < n; k++) {
            const a = ORD[k];
            const callees = ctx.CALLEE.get(a);
            if (!callees || callees.length < 4) { AB[k] = 0; AE[k] = 0; continue; }
            MD[k] = Number(sMod.get(a));
            NM[k] = qs(sName.get(a));
            AB[k] = AC.length;
            for (let i = 0; i < callees.length; i++) {
                const c = callees[i];
                let ci = CIDX.get(c);
                if (ci === undefined) { ci = nc++; CIDX.set(c, ci); DEG.push(0); }
                AC.push(ci);
                DEG[ci]++;
            }
            AE[k] = AC.length;
        }
        const FILL = new Int32Array(nc);
        let p = 0;
        for (let c = 0; c < nc; c++) { FILL[c] = p; p += DEG[c]; }
        const CL = new Int32Array(AC.length);
        const PF = new Int32Array(AC.length);
        for (let k = 0; k < n; k++) {
            const e = AE[k];
            for (let m = AB[k]; m < e; m++) {
                const c = AC[m];
                CL[FILL[c]] = k;
                PF[m] = ++FILL[c];
            }
        }
        const N = new Int32Array(n);
        const SEEN_K = new Int32Array(n);
        const HIT = [];
        for (let k = 0; k < n; k++) {
            const stamp = k + 1;
            HIT.length = 0;
            const e = AE[k];
            for (let m = AB[k]; m < e; m++) {
                const endP = FILL[AC[m]];
                for (let j = PF[m]; j < endP; j++) {
                    const b = CL[j];
                    if (SEEN_K[b] !== stamp) { SEEN_K[b] = stamp; N[b] = 1; }
                    else if (++N[b] === 4) HIT.push(b);
                }
            }
            const ma = MD[k];
            for (let i = 0; i < HIT.length; i++) {
                const b = HIT[i];
                if (MD[b] !== ma) ctx.row("[" + NM[k] + ", " + NM[b] + ", " + N[b] + "]");
            }
        }
    },

    "dynShotgun"(ctx) {
        const S = ctx.tables.Symbol;
        if (!S) return;
        const sFid = S.cols.FileID, sName = S.cols.Name;
        for (const [s, callers] of ctx.CALLER) {
            const FIDS = new Set();
            for (let i = 0; i < callers.length; i++) FIDS.add(sFid.get(callers[i]));
            if (FIDS.size >= 8) ctx.r2(qs(sName.get(s)), FIDS.size);
        }
    },

    "dynUntrustedReach"(ctx) {
        const S = ctx.tables.Symbol;
        if (!S) return;
        const sIO = S.cols.NIO, sName = S.cols.Name, sID = S.cols.ID;
        const storeCalls = ctx.loadStoreGraph("calls");
        if (storeCalls) {
            const seeds = [];
            for (let k = 0; k < S.ids.length; k++) {
                const s = S.ids[k];
                if (isfn(S, s) && Number(sIO.get(s)) > 0) seeds.push(k);
            }
            if (seeds.length === 0) return;
            const reached = storeCalls.reachable(new Int32Array(seeds));
            for (let i = 0; i < reached.length; i++) {
                const s = S.ids[reached[i]];
                ctx.row("[" + qs(sName.get(s)) + "], " + sID.get(s));
            }
            return;
        }
        const SEEN = new Set();
        const Q = [];
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            if (isfn(S, s) && Number(sIO.get(s)) > 0) { SEEN.add(s); Q.push(s); }
        }
        for (let head = 0; head < Q.length; head++) {
            const s = Q[head];
            const callees = ctx.CALLEE.get(s);
            if (!callees) continue;
            for (let i = 0; i < callees.length; i++) {
                const y = callees[i];
                if (!SEEN.has(y)) { SEEN.add(y); Q.push(y); }
            }
        }
        for (let i = 0; i < Q.length; i++) {
            const s = Q[i];
            ctx.row("[" + qs(sName.get(s)) + "], " + sID.get(s));
        }
    },
};
