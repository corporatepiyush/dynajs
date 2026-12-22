// Usage: ./dynajs tools/codegraph/cg-lib.js
// library: imported by tools/codegraph/cg-graph.js (with cg-q-ast.js, cg-q-sym.js, cg-q-graph.js; with env CG_IDS it runs as the query worker)
import * as csv from "dyna:csv";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import * as time from "dyna:time";
import { Graph } from "dyna:mmapds";
import { hasStore, readBin } from "./cg-store.js";

export const RELF = {
    calls: "CALLS@Symbol@Symbol",
    def: "DEFINES@File@Symbol",
    inc: "INCLUDES@File@File",
    hGlobal: "HAS@File@Global",
    hDecl: "HAS@File@Decl",
    hImport: "HAS@File@Import",
    hCfg: "HAS@File@Cfg",
    hHazard: "HAS@Symbol@Hazard",
    hAddr: "HAS@Symbol@AddrTaken",
    hAlloc: "HAS@Symbol@Alloc",
    hApi: "HAS@Symbol@ApiUse",
    hLocal: "HAS@Symbol@Local",
    hLock: "HAS@Symbol@Lock",
    hMemop: "HAS@Symbol@Memop",
    hParam: "HAS@Symbol@Param",
    hSecret: "HAS@Symbol@Secret",
    body: "BODY@Symbol@Ast",
};

export function cg_die(msg) {
    const errW = sys.stderr().getWriter();
    errW.write("cg-query: " + msg + "\n");
    errW.close();
    sys.exit(1);
}

export function qs(s) {
    const str = typeof s === "string" ? s : String(s);
    return str.indexOf('"') < 0 ? '"' + str + '"' : '"' + str.replace(/"/g, '\\"') + '"';
}

export function adj_add(A, k, v) {
    let arr = A.get(k);
    if (!arr) { arr = []; A.set(k, arr); }
    arr.push(v);
}

export function cmpv(a, b) {
    return a < b ? -1 : a > b ? 1 : 0;
}

export function order_by(K1, d1, K2, d2, limit) {
    const keys = Object.keys(K1);
    keys.sort((i1, i2) => {
        let r = cmpv(K1[i1], K1[i2]) * d1;
        if (!r) r = cmpv(K2[i1] !== undefined ? K2[i1] : 0, K2[i2] !== undefined ? K2[i2] : 0) * d2;
        if (!r) r = cmpv(Number(i1), Number(i2));
        return r;
    });
    if (limit >= 0 && keys.length > limit) keys.length = limit;
    return keys;
}

export function createContext() {
    const ctx = {
        CG_IN: "",
        CG_OUT: "",
        CG_STAT: "",
        CG_QUERIES: "",
        QGROUP: new Map(),
        QNEED: new Map(),
        QORDER: [],
        WREL: new Set(),

        // Tables: each is { ids: string[], cols: { [name]: Map<string, string> } }
        tables: {
            Symbol: null, File: null, Module: null, Global: null, Hazard: null,
            Decl: null, Import: null, AddrTaken: null, Alloc: null, ApiUse: null,
            Local: null, Lock: null, Memop: null, Param: null, Secret: null, Cfg: null,
        },
        // Relations: Map<string, string[]>
        CALLEE: new Map(), CALLER: new Map(), DEF: new Map(), INC: new Map(), INCBY: new Map(),
        HGLOBAL: new Map(), HDECL: new Map(), HIMPORT: new Map(), HCFG: new Map(),
        HHAZ: new Map(), HADDR: new Map(), HALLOC: new Map(), HAPI: new Map(),
        HLOCAL: new Map(), HLOCK: new Map(), HMEMOP: new Map(), HPARAM: new Map(),
        HSECRET: new Map(), BODY: new Map(),

        // Call properties
        CS: [], CT: [], CN: [], CNS: [], CSM: [], NCALLS: 0,

        // Derived
        HAVE_MOD: false,
        MODBY: new Map(),
        MODCALL: new Map(),
        MODCALLBY: new Map(),
        DIRECT: new Map(),
        X1: new Map(),
        X2: new Map(),
        X3: new Map(),

        // Output state
        QOUT: null,
        QHDR: "k",
        NROWS: 0,
        outBuf: [],

        // AST state (populated by cg-q-ast.js)
        ast: null,

        // Binary store state
        useStore: false,
        storeDir: "",
        _binCache: new Map(),

        readTableBin(name) {
            let v = ctx._binCache.get(name);
            if (v !== undefined) return v;
            const p = ctx.storeDir + "/t_" + name + ".bin";
            v = file.exists(p) ? readBin(p) : null;
            ctx._binCache.set(name, v);
            return v;
        },

        loadStoreGraph(name) {
            if (!ctx.useStore) return null;
            const p = ctx.storeDir + "/" + name + ".gr";
            return file.exists(p + "/meta.mds") ? Graph.open({ path: new file.Path(p), readOnly: true }) : null;
        },

        csvPath(name) {
            const f = ctx.CG_IN + "/" + name + ".csv";
            return file.exists(f) ? f : null;
        },

        openCsv(name) {
            const f = ctx.csvPath(name);
            if (!f) return null;
            return csv.index(new file.Path(f));
        },

        openOut(path) {
            ctx.QOUT = new file.FileWriter(path, { bufferSize: 262144 });
        },

        closeOut() {
            if (ctx.QOUT) {
                ctx.QOUT.close();
                ctx.QOUT = null;
            }
        },

        row(s) {
            if (ctx.QOUT) {
                if (ctx.NROWS++ === 0) ctx.QOUT.write(ctx.QHDR + "\n");
                ctx.QOUT.write(s + "\n");
            } else {
                if (ctx.NROWS++ === 0) ctx.outBuf.push(ctx.QHDR);
                ctx.outBuf.push(s);
            }
        },
        r1(a) { ctx.row("[" + a + "]"); },
        r2(a, b) { ctx.row("[" + a + ", " + b + "]"); },
        r3(a, b, c) { ctx.row("[" + a + ", " + b + ", " + c + "]"); },
        r4(a, b, c, d) { ctx.row("[" + a + ", " + b + ", " + c + ", " + d + "]"); },

        flushOut(path) {
            if (ctx.outBuf.length > 0) {
                file.writeFile(path, ctx.outBuf.join("\n") + "\n");
            } else {
                file.writeFile(path, "");
            }
            ctx.outBuf.length = 0;
        },

        rdNode(tbl, colList) {
            const T = { ids: [], cols: {} };
            for (let i = 0; i < colList.length; i++) T.cols[colList[i]] = new Map();
            if (ctx.useStore) {
                const raw = ctx.readTableBin(tbl);
                if (!raw || !raw.id || raw.id.length === 0) return T;
                const n = raw.id.length;
                const ids = new Array(n);
                for (let r = 0; r < n; r++) ids[r] = String(raw.id[r]);
                T.ids = ids;
                for (let c = 0; c < colList.length; c++) {
                    const colName = colList[c];
                    const vals = raw[colName];
                    if (vals === undefined) cg_die("no column " + colName + " in store table " + tbl);
                    const mp = T.cols[colName];
                    for (let r = 0; r < n; r++) mp.set(ids[r], String(vals[r]));
                }
                return T;
            }
            const f = ctx.csvPath("node_" + tbl);
            if (!f) return T;
            const idx = csv.index(new file.Path(f));
            const H = new Map();
            const hdrs = idx.headers;
            for (let i = 0; i < hdrs.length; i++) {
                const raw = hdrs[i];
                const h = raw.replace(/:[^:]*$/, "");
                if (h !== "") H.set(h, i);
                if (raw === ":START_ID") H.set("s", i);
                if (raw === ":END_ID") H.set("t", i);
            }
            const colIndices = [];
            for (let i = 0; i < colList.length; i++) {
                const ci = H.get(colList[i]);
                if (ci === undefined) cg_die("no column " + colList[i] + " in " + f);
                colIndices.push(ci);
            }
            const n = idx.rowCount;
            if (n === 0) return T;
            const ids = idx.column(0);
            T.ids = ids;
            for (let c = 0; c < colList.length; c++) {
                const vals = idx.column(colIndices[c]);
                const mp = T.cols[colList[c]];
                for (let r = 0; r < n; r++) mp.set(ids[r], vals[r]);
            }
            return T;
        },

        rdRel(alias, A, rev) {
            if (!(alias in RELF)) cg_die("unknown relation " + alias);
            if (ctx.useStore) {
                const SPEC = {
                    calls: ["Calls", "s", "t"],
                    def: ["Symbol", "FileID", "id"],
                    inc: ["Includes", "s", "t"],
                    hGlobal: ["Global", "FileID", "id"],
                    hDecl: ["Decl", "FileID", "id"],
                    hImport: ["Import", "FileID", "id"],
                    hCfg: ["Cfg", "FileID", "id"],
                    hHazard: ["Hazard", "SymbolID", "id"],
                    hAddr: ["AddrTaken", "SymbolID", "id", "HasSym"],
                    hAlloc: ["Alloc", "SymbolID", "id"],
                    hApi: ["ApiUse", "SymbolID", "id"],
                    hLocal: ["Local", "SymbolID", "id"],
                    hLock: ["Lock", "SymbolID", "id"],
                    hMemop: ["Memop", "SymbolID", "id"],
                    hParam: ["Param", "SymbolID", "id"],
                    hSecret: ["Secret", "SymbolID", "id"],
                    body: ["Body", "s", "t"],
                };
                const sp = SPEC[alias];
                const raw = ctx.readTableBin(sp[0]);
                if (!raw) return;
                const c0 = raw[sp[1]], c1 = raw[sp[2]];
                if (!c0 || c0.length === 0) return;
                const filt = sp[3] ? raw[sp[3]] : null;
                const n = c0.length;
                if (rev) {
                    for (let i = 0; i < n; i++) {
                        if (filt && filt[i] !== "true") continue;
                        adj_add(A, String(c1[i]), String(c0[i]));
                    }
                } else {
                    for (let i = 0; i < n; i++) {
                        if (filt && filt[i] !== "true") continue;
                        adj_add(A, String(c0[i]), String(c1[i]));
                    }
                }
                return;
            }
            const f = ctx.csvPath("rel_" + RELF[alias]);
            if (!f) return;
            const idx = csv.index(new file.Path(f));
            const n = idx.rowCount;
            if (n === 0) return;
            const c0 = idx.column(0);
            const c1 = idx.column(1);
            if (rev) {
                for (let i = 0; i < n; i++) adj_add(A, c1[i], c0[i]);
            } else {
                for (let i = 0; i < n; i++) adj_add(A, c0[i], c1[i]);
            }
        },

        rdCallp() {
            if (ctx.useStore) {
                const raw = ctx.readTableBin("Calls");
                if (!raw || !raw.s || raw.s.length === 0) { ctx.NCALLS = 0; return; }
                const n = raw.s.length;
                ctx.NCALLS = n;
                ctx.CS = new Array(n);
                ctx.CT = new Array(n);
                for (let i = 0; i < n; i++) {
                    ctx.CS[i] = String(raw.s[i]);
                    ctx.CT[i] = String(raw.t[i]);
                }
                ctx.CN = new Int32Array(raw.n);
                ctx.CNS = new Int32Array(raw.ns);
                ctx.CSM = new Int32Array(raw.sameModule);
                return;
            }
            const f = ctx.csvPath("rel_" + RELF.calls);
            if (!f) { ctx.NCALLS = 0; return; }
            const idx = csv.index(new file.Path(f));
            const H = new Map();
            for (let i = 0; i < idx.headers.length; i++) {
                const h = idx.headers[i].replace(/:[^:]*$/, "");
                if (h !== "") H.set(h, i);
            }
            const n = idx.rowCount;
            ctx.NCALLS = n;
            if (n === 0) return;
            ctx.CS = idx.column(0);
            ctx.CT = idx.column(1);
            ctx.CN = idx.column(H.get("n"), "i32");
            ctx.CNS = idx.column(H.get("ns"), "i32");
            ctx.CSM = idx.column(H.get("sameModule"), "i32");
        },

        loadNeeds(ids) {
            const WANT = new Map();
            for (let i = 0; i < ids.length; i++) {
                const id = ids[i];
                if (!ctx.QNEED.has(id)) cg_die("unknown query " + id);
                const needStr = ctx.QNEED.get(id);
                if (!needStr) continue;
                const toks = needStr.split(" ");
                for (let j = 0; j < toks.length; j++) {
                    const tok = toks[j];
                    if (!tok) continue;
                    const colon = tok.indexOf(":");
                    if (colon >= 0) {
                        const t = tok.slice(0, colon);
                        const cols = tok.slice(colon + 1).split(",");
                        let set = WANT.get(t);
                        if (!set) { set = new Set(); WANT.set(t, set); }
                        for (let k = 0; k < cols.length; k++) if (cols[k]) set.add(cols[k]);
                    } else {
                        ctx.WREL.add(tok);
                    }
                }
            }
            for (const [tbl, colSet] of WANT) {
                if (!(tbl in ctx.tables)) cg_die("unknown table " + tbl);
                ctx.tables[tbl] = ctx.rdNode(tbl, Array.from(colSet));
            }
            for (const s of ctx.WREL) {
                if (s === "callp") ctx.rdCallp();
                else if (s === "calls") ctx.rdRel("calls", ctx.CALLEE, false);
                else if (s === "<calls") ctx.rdRel("calls", ctx.CALLER, true);
                else if (s === "def") ctx.rdRel("def", ctx.DEF, false);
                else if (s === "inc") ctx.rdRel("inc", ctx.INC, false);
                else if (s === "<inc") ctx.rdRel("inc", ctx.INCBY, true);
                else if (s === "hGlobal") ctx.rdRel("hGlobal", ctx.HGLOBAL, false);
                else if (s === "hDecl") ctx.rdRel("hDecl", ctx.HDECL, false);
                else if (s === "hImport") ctx.rdRel("hImport", ctx.HIMPORT, false);
                else if (s === "hCfg") ctx.rdRel("hCfg", ctx.HCFG, false);
                else if (s === "hHazard") ctx.rdRel("hHazard", ctx.HHAZ, false);
                else if (s === "hAddr") ctx.rdRel("hAddr", ctx.HADDR, false);
                else if (s === "hAlloc") ctx.rdRel("hAlloc", ctx.HALLOC, false);
                else if (s === "hApi") ctx.rdRel("hApi", ctx.HAPI, false);
                else if (s === "hLocal") ctx.rdRel("hLocal", ctx.HLOCAL, false);
                else if (s === "hLock") ctx.rdRel("hLock", ctx.HLOCK, false);
                else if (s === "hMemop") ctx.rdRel("hMemop", ctx.HMEMOP, false);
                else if (s === "hParam") ctx.rdRel("hParam", ctx.HPARAM, false);
                else if (s === "hSecret") ctx.rdRel("hSecret", ctx.HSECRET, false);
                else if (s === "body") ctx.rdRel("body", ctx.BODY, false);
                else if (s !== "ast") cg_die("unknown relation " + s);
            }
        },

        deriveModcalls() {
            if (ctx.HAVE_MOD) return;
            ctx.HAVE_MOD = true;
            const M = ctx.tables.Module;
            const S = ctx.tables.Symbol;
            if (M) {
                const cgid = M.cols.cgid;
                for (let i = 0; i < M.ids.length; i++) {
                    const m = M.ids[i];
                    ctx.MODBY.set(Number(cgid.get(m)), m);
                }
            }
            if (!S) return;
            const smod = S.cols.ModuleID;
            for (const [s, targets] of ctx.CALLEE) {
                const a = ctx.MODBY.get(Number(smod.get(s)));
                if (a === undefined) continue;
                for (let k = 0; k < targets.length; k++) {
                    const b = ctx.MODBY.get(Number(smod.get(targets[k])));
                    if (b === undefined || a === b) continue;
                    let sa = ctx.MODCALL.get(a);
                    if (!sa) { sa = new Set(); ctx.MODCALL.set(a, sa); }
                    sa.add(b);
                    let sb = ctx.MODCALLBY.get(b);
                    if (!sb) { sb = new Set(); ctx.MODCALLBY.set(b, sb); }
                    sb.add(a);
                }
            }
        },

        deriveX() {
            const S = ctx.tables.Symbol;
            const HZ = ctx.tables.Hazard;
            if (!S) return;
            const hzCat = HZ ? HZ.cols.Category : null;
            const hzPat = HZ ? HZ.cols.Pattern : null;
            const hzN = HZ ? HZ.cols.N : null;
            for (let k = 0; k < S.ids.length; k++) {
                const s = S.ids[k];
                let d = 0;
                const hlist = ctx.HHAZ.get(s);
                if (hlist && HZ) {
                    for (let i = 0; i < hlist.length; i++) {
                        const h = hlist[i];
                        const pat = hzPat.get(h);
                        if (hzCat.get(h) === "alloc" && pat !== "free" && !pat.toLowerCase().endsWith("free")) {
                            d += Number(hzN.get(h));
                        }
                    }
                }
                ctx.DIRECT.set(s, d);
                ctx.X1.set(s, 0);
                ctx.X2.set(s, 0);
                ctx.X3.set(s, 0);
            }
            for (let i = 0; i < ctx.NCALLS; i++) {
                const cs = ctx.CS[i], ct = ctx.CT[i], cns = ctx.CNS[i];
                ctx.X1.set(cs, (ctx.X1.get(cs) || 0) + cns * (ctx.DIRECT.get(ct) || 0));
            }
            for (let i = 0; i < ctx.NCALLS; i++) {
                const cs = ctx.CS[i], ct = ctx.CT[i], cns = ctx.CNS[i];
                ctx.X2.set(cs, (ctx.X2.get(cs) || 0) + cns * (ctx.X1.get(ct) || 0));
            }
            for (let i = 0; i < ctx.NCALLS; i++) {
                const cs = ctx.CS[i], ct = ctx.CT[i], cns = ctx.CNS[i];
                ctx.X3.set(cs, (ctx.X3.get(cs) || 0) + cns * (ctx.X2.get(ct) || 0));
            }
        },

        registerQueries() {
            const text = file.readFile(ctx.CG_QUERIES);
            const lines = text.split("\n");
            for (let i = 0; i < lines.length; i++) {
                const line = lines[i];
                if (!line) continue;
                const P = line.split("\t");
                if (P[0] === "query") continue;
                ctx.QGROUP.set(P[0], P[1]);
                ctx.QNEED.set(P[0], P[2] || "");
                ctx.QORDER.push(P[0]);
            }
        },
    };
    return ctx;
}

async function runWorker() {
    const ctx = createContext();
    ctx.CG_IN = sys.getEnv("CG_IN") || "";
    ctx.CG_OUT = sys.getEnv("CG_OUT") || "";
    ctx.CG_STAT = sys.getEnv("CG_STAT") || "";
    ctx.CG_QUERIES = sys.getEnv("CG_QUERIES") || "";
    ctx.useStore = hasStore(ctx.CG_IN);
    ctx.storeDir = ctx.CG_IN + "/store";
    const idsStr = sys.getEnv("CG_IDS") || "";
    const ids = idsStr.split(" ").filter(Boolean);

    const [qAst, qSym, qGraph] = await Promise.all([
        import("./cg-q-ast.js"),
        import("./cg-q-sym.js"),
        import("./cg-q-graph.js"),
    ]);
    const QFN = Object.assign({}, qAst.QUERIES, qSym.QUERIES, qGraph.QUERIES);

    ctx.registerQueries();
    file.writeFile(ctx.CG_STAT, "@pid\t" + sys.pid() + "\n");

    let t0 = time.nowMillis();
    ctx.loadNeeds(ids);
    if (ctx.WREL.has("ast")) qAst.ast_load(ctx, ids);
    file.writeFile(ctx.CG_STAT, "@load\t0\t0\t" + Math.trunc(time.nowMillis() - t0) + "\n", { append: true });

    for (let i = 0; i < ids.length; i++) {
        const id = ids[i];
        const fn = QFN[id];
        if (!fn) cg_die("no function for query " + id);
        ctx.QHDR = id === "dynCloneDensity" ? "k, m" : id === "dynUntrustedReach" ? "k, id" : "k";
        ctx.NROWS = 0;
        ctx.outBuf.length = 0;
        ctx.openOut(ctx.CG_OUT + "/" + id + ".out");
        t0 = time.nowMillis();
        try {
            await fn(ctx);
        } finally {
            ctx.closeOut();
        }
        file.writeFile(ctx.CG_STAT, id + "\t0\t" + ctx.NROWS + "\t" + Math.trunc(time.nowMillis() - t0) + "\n", { append: true });
    }
}

if (sys.getEnv("CG_IDS")) {
    runWorker().catch((err) => {
        cg_die(err && err.stack ? err.stack : String(err));
    });
}
