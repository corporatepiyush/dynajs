// library: imported by tools/codegraph/cg-lib.js (the symbol queries of tools/codegraph/cg-queries.tsv)
import { qs, adj_add, order_by } from "./cg-lib.js";

function isfn(S, s) { return S.cols.Kind.get(s) === "function"; }
function istest(F, f) { return F.cols.isTest.get(f) === "true"; }
function srel(F, f) { return (F.cols.path.get(f) || "").slice(4); }

function moduleIndex(ctx) {
    const M = ctx.tables.Module;
    if (!M) return;
    const cgid = M.cols.cgid;
    for (let i = 0; i < M.ids.length; i++) {
        const m = M.ids[i];
        ctx.MODBY.set(Number(cgid.get(m)), m);
    }
}

function getAddrIndex(ctx) {
    if (ctx.ADDRN) return ctx.ADDRN;
    const ADDRN = new Map();
    const AT = ctx.tables.AddrTaken;
    if (AT) {
        const nm = AT.cols.Name;
        for (let i = 0; i < AT.ids.length; i++) {
            const a = AT.ids[i];
            adj_add(ADDRN, nm.get(a), a);
        }
    }
    ctx.ADDRN = ADDRN;
    return ADDRN;
}

const Q13_WORDS = new Set(["atoi", "atol", "atoll", "atof", "strtol", "strtoll", "strtoul", "strtoull", "strtod", "strtof", "strtoimax", "strtoumax"]);
const Q15_WORDS = new Set(["printf", "fprintf", "sprintf", "snprintf", "vprintf", "vfprintf", "vsprintf", "vsnprintf", "syslog"]);
const Q37_WORDS = new Set(["system", "popen", "execve", "execl", "execlp", "execvp", "execv", "fork", "posix_spawn", "posix_spawnp", "vfork", "wordexp", "dlopen", "dlmopen", "mktemp", "tmpnam", "tempnam", "access"]);
const Q4_WORDS = new Set(["malloc", "calloc", "realloc", "free", "aligned_alloc", "posix_memalign", "memalign", "valloc", "reallocarray", "strdup", "strndup"]);
const Q46_WORDS = new Set(["memcpy", "memmove", "strncpy", "strncat", "snprintf"]);
const Q56_OPEN = new Set(["open", "openat", "creat", "fopen", "fdopen", "opendir", "socket", "accept", "accept4", "mmap", "popen", "tmpfile"]);
const Q56_CLOSE = new Set(["close", "fclose", "closedir", "munmap", "pclose", "shutdown"]);
const Q62_CATS = new Set(["io", "stdio", "alloc", "memory"]);

function hazardSum(ctx, wordSet, needio) {
    const F = ctx.tables.File, S = ctx.tables.Symbol, HZ = ctx.tables.Hazard;
    if (!F || !S || !HZ) return;
    const N = new Map();
    const sName = S.cols.Name, sIO = S.cols.NIO, sStdio = S.cols.NStdio;
    const hPat = HZ.cols.Pattern, hN = HZ.cols.N;
    for (const [f, syms] of ctx.DEF) {
        if (istest(F, f)) continue;
        for (let i = 0; i < syms.length; i++) {
            const s = syms[i];
            if (needio && !(Number(sIO.get(s)) > 0 || Number(sStdio.get(s)) > 0)) continue;
            const hz = ctx.HHAZ.get(s);
            if (hz) {
                for (let j = 0; j < hz.length; j++) {
                    const h = hz[j];
                    if (wordSet.has(hPat.get(h))) N.set(s, (N.get(s) || 0) + Number(hN.get(h)));
                }
            }
        }
    }
    for (const [s, cnt] of N) ctx.r2(qs(sName.get(s)), cnt);
}

function addrVisible(ctx, S, F, s, f) {
    const ADDRN = getAddrIndex(ctx);
    const nm = S.cols.Name.get(s);
    const list = ADDRN.get(nm);
    if (!list) return false;
    if (Number(S.cols.IsStatic.get(s)) === 0 || (F.cols.ext.get(f) || "").startsWith("h")) return true;
    const sfid = S.cols.FileID.get(s);
    const atFid = ctx.tables.AddrTaken.cols.FileID;
    for (let j = 0; j < list.length; j++) if (atFid.get(list[j]) === sfid) return true;
    return false;
}

function clonePairs(ctx, emit) {
    const S = ctx.tables.Symbol;
    if (!S) return;
    const GRP = new Map();
    const sSloc = S.cols.Sloc, sCyc = S.cols.Cyclomatic, sPar = S.cols.NParams;
    const sRet = S.cols.NReturns, sBr = S.cols.NBranches, sID = S.cols.ID;
    const sFid = S.cols.FileID, sName = S.cols.Name, sMod = S.cols.ModuleID;
    for (let k = 0; k < S.ids.length; k++) {
        const s = S.ids[k];
        if (!isfn(S, s) || Number(sSloc.get(s)) < 20) continue;
        const key = sSloc.get(s) + "," + sCyc.get(s) + "," + sPar.get(s) + "," + sRet.get(s) + "," + sBr.get(s);
        adj_add(GRP, key, s);
    }
    const CNT = new Map(), DA = new Map(), SEEN = new Set();
    for (const list of GRP.values()) {
        const n = list.length;
        for (let i = 0; i < n; i++) {
            const a = list[i];
            const ida = Number(sID.get(a));
            const fa = sFid.get(a);
            for (let j = 0; j < n; j++) {
                const b = list[j];
                if (!(ida < Number(sID.get(b))) || fa === sFid.get(b)) continue;
                if (emit) ctx.r2(qs(sName.get(a)), qs(sName.get(b)));
                else {
                    const m = sMod.get(a);
                    CNT.set(m, (CNT.get(m) || 0) + 1);
                    if (!SEEN.has(a)) { SEEN.add(a); DA.set(m, (DA.get(m) || 0) + 1); }
                }
            }
        }
    }
    if (!emit) {
        for (const [m, cnt] of CNT) ctx.row("[" + cnt + ", " + (DA.get(m) || 0) + "], " + m);
    }
}

export const QUERIES = {
    "mM1"(ctx) {
        moduleIndex(ctx);
        const S = ctx.tables.Symbol, M = ctx.tables.Module;
        if (!S || !M) return;
        const N = new Map(), FP = new Map(), U = new Map();
        const sMod = S.cols.ModuleID, sFp = S.cols.NFnptrCalls, sUn = S.cols.NUnresolvedCalls;
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            if (!isfn(S, s)) continue;
            const m = ctx.MODBY.get(Number(sMod.get(s)));
            if (m === undefined) continue;
            N.set(m, (N.get(m) || 0) + 1);
            FP.set(m, (FP.get(m) || 0) + Number(sFp.get(s)));
            U.set(m, (U.get(m) || 0) + Number(sUn.get(s)));
        }
        const mName = M.cols.name;
        for (const [m, cnt] of N) ctx.r4(qs(mName.get(m)), cnt, FP.get(m), U.get(m));
    },

    "mM4"(ctx) {
        ctx.deriveX();
        const S = ctx.tables.Symbol;
        if (!S) return;
        const sName = S.cols.Name;
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            if (!isfn(S, s)) continue;
            const d = ctx.DIRECT.get(s) || 0;
            const t = d + (ctx.X1.get(s) || 0) + (ctx.X2.get(s) || 0) + (ctx.X3.get(s) || 0);
            if (t >= 8) ctx.r3(qs(sName.get(s)), t, d);
        }
    },

    "mM5"(ctx) {
        moduleIndex(ctx);
        const S = ctx.tables.Symbol, M = ctx.tables.Module;
        if (!S || !M) return;
        const sMod = S.cols.ModuleID, mName = M.cols.name;
        const E = new Map(), N = new Map();
        for (let i = 0; i < ctx.NCALLS; i++) {
            if (ctx.CSM[i] !== 0) continue;
            const ma = ctx.MODBY.get(Number(sMod.get(ctx.CS[i])));
            const mb = ctx.MODBY.get(Number(sMod.get(ctx.CT[i])));
            if (ma === undefined || mb === undefined) continue;
            const key = ma + "\0" + mb;
            E.set(key, (E.get(key) || 0) + 1);
            N.set(key, (N.get(key) || 0) + ctx.CN[i]);
        }
        for (const [key, cnt] of E) {
            const sep = key.indexOf("\0");
            ctx.r4(qs(mName.get(key.slice(0, sep))), qs(mName.get(key.slice(sep + 1))), cnt, N.get(key));
        }
    },

    "mM10"() {}, "mM11"() {}, "mM12"() {}, "mM33"() {}, "qQ33"() {}, "qQ66"() {}, "qQ68"() {},

    "mM16"(ctx) {
        const CF = ctx.tables.Cfg;
        if (!CF) return;
        const cCfg = CF.cols.IsConfig, cExpr = CF.cols.Expr;
        const N = new Map(), FS = new Map(), SEEN = new Set();
        for (const [f, list] of ctx.HCFG) {
            for (let i = 0; i < list.length; i++) {
                const c = list[i];
                if (Number(cCfg.get(c)) !== 1) continue;
                const e = cExpr.get(c);
                N.set(e, (N.get(e) || 0) + 1);
                const sk = e + "\0" + f;
                if (!SEEN.has(sk)) { SEEN.add(sk); FS.set(e, (FS.get(e) || 0) + 1); }
            }
        }
        for (const [e, cnt] of N) ctx.r3(qs(e), cnt, FS.get(e));
    },

    "mM25"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol;
        if (!F || !S) return;
        const sMod = S.cols.ModuleID, sName = S.cols.Name;
        const N = new Map(), SEEN = new Set();
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const callers = ctx.CALLER.get(s);
                if (!isfn(S, s) || !callers) continue;
                for (let j = 0; j < callers.length; j++) {
                    const a = callers[j];
                    if (a === s) continue;
                    const sk = s + "\0" + sMod.get(a);
                    if (!SEEN.has(sk)) { SEEN.add(sk); N.set(s, (N.get(s) || 0) + 1); }
                }
            }
        }
        for (const [s, cnt] of N) if (cnt > 5) ctx.r2(qs(sName.get(s)), cnt);
    },

    "mM28"(ctx) {
        const F = ctx.tables.File, G = ctx.tables.Global, S = ctx.tables.Symbol, M = ctx.tables.Module;
        if (!F || !M) return;
        const A = new Map(), W = new Map(), WS = new Map();
        if (G) {
            const gConst = G.cols.IsConst, gMod = G.cols.ModuleID;
            for (const [f, list] of ctx.HGLOBAL) {
                if (istest(F, f)) continue;
                for (let i = 0; i < list.length; i++) {
                    const g = list[i];
                    if (Number(gConst.get(g)) === 0) {
                        const mid = Number(gMod.get(g));
                        A.set(mid, (A.get(mid) || 0) + 1);
                    }
                }
            }
        }
        if (S) {
            const sGw = S.cols.NGlobalWrite, sMod = S.cols.ModuleID;
            for (const [f, syms] of ctx.DEF) {
                if (istest(F, f)) continue;
                for (let i = 0; i < syms.length; i++) {
                    const s = syms[i];
                    const gw = Number(sGw.get(s));
                    if (isfn(S, s) && gw > 0) {
                        const mid = Number(sMod.get(s));
                        W.set(mid, (W.get(mid) || 0) + 1);
                        WS.set(mid, (WS.get(mid) || 0) + gw);
                    }
                }
            }
        }
        const mCgid = M.cols.cgid, mName = M.cols.name;
        for (let k = 0; k < M.ids.length; k++) {
            const mid = Number(mCgid.get(M.ids[k]));
            const av = A.get(mid) || 0, wv = W.get(mid) || 0;
            if (av + wv > 0) ctx.r4(qs(mName.get(M.ids[k])), av, wv, WS.get(mid) || 0);
        }
    },

    "mM30"(ctx) {
        const S = ctx.tables.Symbol, AL = ctx.tables.Alloc;
        if (!S || !AL) return;
        const alFn = AL.cols.Fn, alSz = AL.cols.SizeExpr, sName = S.cols.Name;
        const N = new Map(), W = new Map(), C = new Map(), SEEN = new Set();
        for (const [s, list] of ctx.HALLOC) {
            const sn = sName.get(s);
            for (let i = 0; i < list.length; i++) {
                const a = list[i];
                const fn = alFn.get(a);
                N.set(fn, (N.get(fn) || 0) + 1);
                W.set(fn, (W.get(fn) || 0) + ((alSz.get(a) || "").includes("sizeof") ? 1 : 0));
                const sk = fn + "\0" + sn;
                if (!SEEN.has(sk)) { SEEN.add(sk); C.set(fn, (C.get(fn) || 0) + 1); }
            }
        }
        for (const [fn, cnt] of N) ctx.r4(qs(fn), cnt, W.get(fn), C.get(fn));
    },

    "mM35"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol;
        if (!F || !S) return;
        const sSloc = S.cols.Sloc, sCyc = S.cols.Cyclomatic, sPar = S.cols.NParams, sCalls = S.cols.NCalls;
        const N = new Map();
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                if (isfn(S, s) && Number(sSloc.get(s)) >= 10 && Number(sCyc.get(s)) >= 3) {
                    const sig = sSloc.get(s) + "/" + sCyc.get(s) + "/" + sPar.get(s) + "/" + sCalls.get(s);
                    N.set(sig, (N.get(sig) || 0) + 1);
                }
            }
        }
        for (const [sig, cnt] of N) if (cnt > 1) ctx.r2(qs(sig), cnt);
    },

    "mM36"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, PA = ctx.tables.Param;
        if (!F || !S || !PA) return;
        const sRes = S.cols.NRestrict, sName = S.cols.Name, pRef = PA.cols.IsRef, pType = PA.cols.Type;
        const N = new Map();
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const params = ctx.HPARAM.get(s);
                if (!isfn(S, s) || Number(sRes.get(s)) !== 0 || !params) continue;
                const CNT = new Map();
                for (let j = 0; j < params.length; j++) {
                    const a = params[j];
                    if (Number(pRef.get(a)) === 1) {
                        const t = pType.get(a) || "";
                        CNT.set(t, (CNT.get(t) || 0) + 1);
                    }
                }
                for (const [t, cnt] of CNT) if (t !== "" && cnt > 1) N.set(s, (N.get(s) || 0) + cnt);
            }
        }
        for (const [s, cnt] of N) ctx.r2(qs(sName.get(s)), cnt);
    },

    "mM38"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, DC = ctx.tables.Decl;
        if (!F || !S || !DC) return;
        const ALLN = new Map(), INH = new Set();
        const dcName = DC.cols.Name;
        for (let k = 0; k < DC.ids.length; k++) {
            const nm = dcName.get(DC.ids[k]);
            ALLN.set(nm, (ALLN.get(nm) || 0) + 1);
        }
        const fExt = F.cols.ext;
        for (const [f, list] of ctx.HDECL) {
            if (fExt.get(f) === "h") for (let i = 0; i < list.length; i++) INH.add(dcName.get(list[i]));
        }
        const sName = S.cols.Name, sStat = S.cols.IsStatic, sInl = S.cols.IsInline, sFan = S.cols.FanIn;
        for (const [f, syms] of ctx.DEF) {
            if (fExt.get(f) !== "c") continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const d = sName.get(s);
                if (isfn(S, s) && Number(sStat.get(s)) === 0 && Number(sInl.get(s)) === 0 && INH.has(d)) {
                    ctx.r3(qs(d), sFan.get(s), ALLN.get(d) || 0);
                }
            }
        }
    },

    "mM40"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, LO = ctx.tables.Local;
        if (!F || !S || !LO) return;
        const lInit = LO.cols.HasInit, sName = S.cols.Name;
        const N = new Map(), U = new Map();
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const locs = ctx.HLOCAL.get(s);
                if (!isfn(S, s) || !locs) continue;
                let uninit = 0;
                for (let j = 0; j < locs.length; j++) if (Number(lInit.get(locs[j])) === 0) uninit++;
                N.set(s, (N.get(s) || 0) + locs.length);
                U.set(s, (U.get(s) || 0) + uninit);
            }
        }
        for (const [s, cnt] of N) {
            const u = U.get(s) || 0;
            if (u >= 3) ctx.r3(qs(sName.get(s)), cnt, u);
        }
    },

    "mM41"(ctx) {
        const S = ctx.tables.Symbol, LK = ctx.tables.Lock;
        if (!S || !LK) return;
        const lName = LK.cols.Name, sFid = S.cols.FileID;
        const C = new Map(), FN = new Map(), FF = new Map(), A = new Set(), B = new Set();
        for (const [s, list] of ctx.HLOCK) {
            const fid = sFid.get(s);
            for (let i = 0; i < list.length; i++) {
                const n = lName.get(list[i]);
                C.set(n, (C.get(n) || 0) + 1);
                const ak = n + "\0" + s;
                if (!A.has(ak)) { A.add(ak); FN.set(n, (FN.get(n) || 0) + 1); }
                const bk = n + "\0" + fid;
                if (!B.has(bk)) { B.add(bk); FF.set(n, (FF.get(n) || 0) + 1); }
            }
        }
        for (const [n, cnt] of C) ctx.r4(qs(n), FN.get(n), cnt, FF.get(n));
    },

    "mM43"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol;
        if (!F || !S) return;
        const fExt = F.cols.ext, sStat = S.cols.IsStatic, sInl = S.cols.IsInline, sFan = S.cols.FanIn;
        const N = new Map(), FAN = new Map();
        for (const [f, syms] of ctx.DEF) {
            if (fExt.get(f) !== "h") continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                if (isfn(S, s) && Number(sStat.get(s)) === 1 && Number(sInl.get(s)) === 1) {
                    N.set(f, (N.get(f) || 0) + 1);
                    FAN.set(f, (FAN.get(f) || 0) + Number(sFan.get(s)));
                }
            }
        }
        for (const [f, cnt] of N) ctx.r3(qs(srel(F, f)), cnt, FAN.get(f));
    },

    "mM44"(ctx) {
        moduleIndex(ctx);
        const F = ctx.tables.File, S = ctx.tables.Symbol, M = ctx.tables.Module;
        if (!F || !S || !M) return;
        const sRet = S.cols.NReturns, sMod = S.cols.ModuleID;
        const sNull = S.cols.RetNull, sNeg = S.cols.RetNeg, sZero = S.cols.RetZero;
        const N = new Map(), MX = new Map();
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                if (!isfn(S, s) || Number(sRet.get(s)) <= 0) continue;
                const m = ctx.MODBY.get(Number(sMod.get(s)));
                if (m === undefined) continue;
                N.set(m, (N.get(m) || 0) + 1);
                const kinds = (Number(sNull.get(s)) > 0 ? 1 : 0) + (Number(sNeg.get(s)) > 0 ? 1 : 0) + (Number(sZero.get(s)) > 0 ? 1 : 0);
                if (kinds >= 2) MX.set(m, (MX.get(m) || 0) + 1);
            }
        }
        const mName = M.cols.name;
        for (const [m, cnt] of N) if (cnt >= 8) ctx.r3(qs(mName.get(m)), cnt, MX.get(m) || 0);
    },

    "mM45"(ctx) {
        const F = ctx.tables.File, DC = ctx.tables.Decl;
        if (!F || !DC) return;
        const fExt = F.cols.ext, dcName = DC.cols.Name;
        const INH = new Set();
        for (const [f, list] of ctx.HDECL) {
            if (fExt.get(f) === "h") for (let i = 0; i < list.length; i++) INH.add(dcName.get(list[i]));
        }
        for (const [f, list] of ctx.HDECL) {
            if (fExt.get(f) !== "c" || list.length < 3) continue;
            let c = 0;
            const SEEN = new Set();
            for (let i = 0; i < list.length; i++) {
                const nm = dcName.get(list[i]);
                if (INH.has(nm) && !SEEN.has(nm)) { SEEN.add(nm); c++; }
            }
            ctx.r3(qs(srel(F, f)), list.length, c);
        }
    },

    "mM48"(ctx) {
        moduleIndex(ctx);
        const S = ctx.tables.Symbol, M = ctx.tables.Module;
        if (!S || !M) return;
        const sEp = S.cols.NEpoll, sUr = S.cols.NUring, sKq = S.cols.NKqueue, sMod = S.cols.ModuleID;
        const N = new Map();
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            if (Number(sEp.get(s)) + Number(sUr.get(s)) + Number(sKq.get(s)) > 0) {
                const m = ctx.MODBY.get(Number(sMod.get(s)));
                if (m !== undefined) N.set(m, (N.get(m) || 0) + 1);
            }
        }
        const mName = M.cols.name;
        for (const [m, cnt] of N) ctx.r2(qs(mName.get(m)), cnt);
    },

    "mM49"(ctx) {
        const F = ctx.tables.File, AP = ctx.tables.ApiUse;
        if (!F || !AP) return;
        const apNS = AP.cols.NS;
        const N = new Map();
        for (const [f, syms] of ctx.DEF) {
            for (let i = 0; i < syms.length; i++) {
                const apis = ctx.HAPI.get(syms[i]);
                if (apis) {
                    for (let j = 0; j < apis.length; j++) {
                        const key = f + "\0" + apNS.get(apis[j]);
                        N.set(key, (N.get(key) || 0) + 1);
                    }
                }
            }
        }
        for (const [key, cnt] of N) {
            const sep = key.indexOf("\0");
            ctx.r3(qs(srel(F, key.slice(0, sep))), qs(key.slice(sep + 1)), cnt);
        }
    },

    "qQ11"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol;
        if (!F || !S) return;
        const sFan = S.cols.FanIn, sPub = S.cols.IsPublic, sTst = S.cols.IsTest;
        const sEnt = S.cols.IsEntrypoint, sGen = S.cols.IsGenerated, sName = S.cols.Name, sSloc = S.cols.Sloc;
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                if (isfn(S, s) && Number(sFan.get(s)) === 0 && Number(sPub.get(s)) === 0 && Number(sTst.get(s)) === 0 && Number(sEnt.get(s)) === 0 && Number(sGen.get(s)) === 0 && !addrVisible(ctx, S, F, s, f)) {
                    ctx.r2(qs(sName.get(s)), sSloc.get(s));
                }
            }
        }
    },

    "qQ12"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, HZ = ctx.tables.Hazard;
        if (!F || !S || !HZ) return;
        const sConc = S.cols.NConcurrency, sName = S.cols.Name, hCat = HZ.cols.Category;
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const hz = ctx.HHAZ.get(s);
                if (Number(sConc.get(s)) <= 0 || !hz) continue;
                for (let j = 0; j < hz.length; j++) {
                    if (hCat.get(hz[j]) === "reentrancy") { ctx.r1(qs(sName.get(s))); break; }
                }
            }
        }
    },

    "qQ13"(ctx) { hazardSum(ctx, Q13_WORDS, true); },
    "qQ15"(ctx) { hazardSum(ctx, Q15_WORDS, false); },

    "qQ16"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol;
        if (!F || !S) return;
        const sAlloc = S.cols.NAlloc, sFree = S.cols.NFree, sName = S.cols.Name;
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                if (Number(sAlloc.get(s)) > 0 && Number(sFree.get(s)) === 0) ctx.r2(qs(sName.get(s)), sAlloc.get(s));
            }
        }
    },

    "qQ25"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, HZ = ctx.tables.Hazard;
        if (!F || !S || !HZ) return;
        const N = new Map(), NF = new Map();
        const hCat = HZ.cols.Category, hPat = HZ.cols.Pattern, hN = HZ.cols.N;
        for (let k = 0; k < HZ.ids.length; k++) {
            const h = HZ.ids[k];
            if (hCat.get(h) === "discard") {
                const pat = hPat.get(h);
                N.set(pat, (N.get(pat) || 0) + Number(hN.get(h)));
            }
        }
        const sName = S.cols.Name, sRet = S.cols.ReturnType;
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            if (isfn(S, s)) { const nm = sName.get(s); NF.set(nm, (NF.get(nm) || 0) + 1); }
        }
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const nm = sName.get(s);
                const cnt = N.get(nm);
                if (!isfn(S, s) || !cnt || NF.get(nm) !== 1) continue;
                const t = (sRet.get(s) || "").trim();
                if (t !== "" && t !== "void" && !t.endsWith(" void")) ctx.r2(qs(nm), cnt);
            }
        }
    },

    "qQ28"(ctx) {
        const F = ctx.tables.File, IM = ctx.tables.Import;
        if (!F || !IM) return;
        const imKind = IM.cols.Kind, imRel = IM.cols.IsRelative;
        for (const [f, list] of ctx.HIMPORT) {
            let n = 0, u = 0;
            for (let i = 0; i < list.length; i++) {
                const x = list[i];
                if (imKind.get(x) !== "include") continue;
                n++;
                if (Number(imRel.get(x)) === 1) u++;
            }
            if (n) ctx.r3(qs(srel(F, f)), u, n - u);
        }
    },

    "qQ30"(ctx) {
        const G = ctx.tables.Global;
        if (!G) return;
        const gStat = G.cols.IsStatic, gConst = G.cols.IsConst, gName = G.cols.Name;
        for (const list of ctx.HGLOBAL.values()) {
            for (let i = 0; i < list.length; i++) {
                const g = list[i];
                if (Number(gStat.get(g)) === 0 && Number(gConst.get(g)) === 0) ctx.r1(qs(gName.get(g)));
            }
        }
    },

    "qQ34"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, G = ctx.tables.Global;
        if (!F || !S) return;
        const sExt = S.cols.NExternalCalls;
        const gStat = G ? G.cols.IsStatic : null, gConst = G ? G.cols.IsConst : null;
        for (const [f, syms] of ctx.DEF) {
            let ec = 0, eg = 0;
            for (let i = 0; i < syms.length; i++) if (isfn(S, syms[i])) ec += Number(sExt.get(syms[i]));
            const globs = ctx.HGLOBAL.get(f);
            if (globs && G) {
                for (let i = 0; i < globs.length; i++) {
                    const g = globs[i];
                    if (Number(gStat.get(g)) === 0 && Number(gConst.get(g)) === 0) eg++;
                }
            }
            if (ec > 0 || eg > 0) ctx.r3(qs(srel(F, f)), eg, ec);
        }
    },

    "qQ35"(ctx) {
        const S = ctx.tables.Symbol;
        if (!S) return;
        const sSig = S.cols.Signature, sGen = S.cols.IsGenerated, sName = S.cols.Name;
        const A = new Set(), B = new Set(), NS = new Map(), NF = new Map();
        for (const [f, syms] of ctx.DEF) {
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const sig = sSig.get(s) || "";
                if (!isfn(S, s) || sig === "" || Number(sGen.get(s)) !== 0) continue;
                const n = sName.get(s);
                const ak = n + "\0" + sig;
                if (!A.has(ak)) { A.add(ak); NS.set(n, (NS.get(n) || 0) + 1); }
                const bk = n + "\0" + f;
                if (!B.has(bk)) { B.add(bk); NF.set(n, (NF.get(n) || 0) + 1); }
            }
        }
        for (const [n, cnt] of NS) if (cnt > 1) ctx.r3(qs(n), cnt, NF.get(n));
    },

    "qQ37"(ctx) {
        const S = ctx.tables.Symbol, HZ = ctx.tables.Hazard;
        if (!S || !HZ) return;
        const sGen = S.cols.IsGenerated, sName = S.cols.Name, hPat = HZ.cols.Pattern, hN = HZ.cols.N;
        for (const [s, list] of ctx.HHAZ) {
            if (Number(sGen.get(s)) !== 0) continue;
            for (let i = 0; i < list.length; i++) {
                const h = list[i];
                const pat = hPat.get(h);
                if (Q37_WORDS.has(pat)) ctx.r3(qs(sName.get(s)), qs(pat), hN.get(h));
            }
        }
    },

    "qQ38"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, SE = ctx.tables.Secret;
        if (!F || !S || !SE) return;
        const sGen = S.cols.IsGenerated, sName = S.cols.Name, seVal = SE.cols.Value, seLine = SE.cols.Line;
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const secs = ctx.HSECRET.get(s);
                if (Number(sGen.get(s)) !== 0 || !secs) continue;
                for (let j = 0; j < secs.length; j++) {
                    const x = secs[j];
                    const v = seVal.get(x) || "";
                    if (!v.startsWith("/") && !v.includes("|") && !v.includes("%")) ctx.r2(qs(sName.get(s)), seLine.get(x));
                }
            }
        }
    },

    "qQ4"(ctx) {
        const F = ctx.tables.File, HZ = ctx.tables.Hazard;
        if (!F || !HZ) return;
        const hCat = HZ.cols.Category, hPat = HZ.cols.Pattern, hN = HZ.cols.N;
        for (const [f, syms] of ctx.DEF) {
            let libc = 0, total = 0;
            for (let i = 0; i < syms.length; i++) {
                const hz = ctx.HHAZ.get(syms[i]);
                if (!hz) continue;
                for (let j = 0; j < hz.length; j++) {
                    const h = hz[j];
                    if (hCat.get(h) !== "alloc") continue;
                    const cnt = Number(hN.get(h));
                    total += cnt;
                    if (Q4_WORDS.has(hPat.get(h))) libc += cnt;
                }
            }
            if (libc > 0 && total - libc > 0) ctx.r3(qs(srel(F, f)), libc, total - libc);
        }
    },

    "qQ41"(ctx) {
        const S = ctx.tables.Symbol, AT = ctx.tables.AddrTaken;
        if (!S || !AT) return;
        const ADDRN = getAddrIndex(ctx);
        const sFan = S.cols.FanIn, sTst = S.cols.IsTest, sName = S.cols.Name, sStat = S.cols.IsStatic, sFid = S.cols.FileID;
        const atHas = AT.cols.HasSym, atFid = AT.cols.FileID;
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            const nm = sName.get(s);
            const list = ADDRN.get(nm);
            if (!isfn(S, s) || Number(sFan.get(s)) !== 0 || Number(sTst.get(s)) !== 0 || !list) continue;
            let n = 0;
            const isStat = Number(sStat.get(s)) !== 0;
            const fid = sFid.get(s);
            for (let j = 0; j < list.length; j++) {
                const a = list[j];
                if (atHas.get(a) === "true" && (!isStat || atFid.get(a) === fid)) n++;
            }
            if (n) ctx.r2(qs(nm), n);
        }
    },

    "qQ42"(ctx) {
        const S = ctx.tables.Symbol, DC = ctx.tables.Decl;
        if (!S || !DC) return;
        const ANY = new Set(), INF = new Set();
        const sStat = S.cols.IsStatic, sName = S.cols.Name, sFid = S.cols.FileID;
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            if (!isfn(S, s)) continue;
            const nm = sName.get(s);
            if (Number(sStat.get(s)) === 0) ANY.add(nm);
            INF.add(nm + "\0" + sFid.get(s));
        }
        const dcName = DC.cols.Name, dcFid = DC.cols.FileID, dcLine = DC.cols.Line;
        for (const list of ctx.HDECL.values()) {
            for (let i = 0; i < list.length; i++) {
                const d = list[i];
                const n = dcName.get(d);
                if (!ANY.has(n) && !INF.has(n + "\0" + dcFid.get(d))) ctx.r2(qs(n), dcLine.get(d));
            }
        }
    },

    "qQ46"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, MO = ctx.tables.Memop;
        if (!F || !S || !MO) return;
        const mFn = MO.cols.Fn, mSb = MO.cols.SizeBuf, mDt = MO.cols.DstTail;
        const mSrc = MO.cols.Src, mSa = MO.cols.SizeArg, mDst = MO.cols.Dst, sName = S.cols.Name;
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const mops = ctx.HMEMOP.get(s);
                if (!mops) continue;
                for (let j = 0; j < mops.length; j++) {
                    const m = mops[j];
                    const fn = mFn.get(m);
                    if (!Q46_WORDS.has(fn)) continue;
                    const b = mSb.get(m) || "";
                    const a = mSa.get(m) || "";
                    if (b === "" || b === (mDt.get(m) || "") || (mSrc.get(m) || "").includes(b) || a.includes("*") || a.includes("+")) continue;
                    ctx.r4(qs(fn), qs(mDst.get(m)), qs(a), qs(sName.get(s)));
                }
            }
        }
    },

    "qQ47"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, AL = ctx.tables.Alloc;
        if (!F || !S || !AL) return;
        const alSz = AL.cols.SizeExpr, sName = S.cols.Name;
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const allocs = ctx.HALLOC.get(s);
                if (!allocs) continue;
                for (let j = 0; j < allocs.length; j++) {
                    const e = alSz.get(allocs[j]) || "";
                    if (e !== "" && !e.includes("sizeof")) ctx.r2(qs(e), qs(sName.get(s)));
                }
            }
        }
    },

    "qQ48"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, G = ctx.tables.Global;
        if (!F || !S) return;
        const sGw = S.cols.NGlobalWrite, sName = S.cols.Name;
        const gConst = G ? G.cols.IsConst : null;
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            let n = 0;
            const globs = ctx.HGLOBAL.get(f);
            if (globs && G) for (let i = 0; i < globs.length; i++) if (Number(gConst.get(globs[i])) === 0) n++;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                if (isfn(S, s) && Number(sGw.get(s)) > 0) ctx.r3(qs(sName.get(s)), sGw.get(s), n);
            }
        }
    },

    "qQ51"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol;
        if (!F || !S) return;
        const sVar = S.cols.IsVariadic, sFmt = S.cols.NVariadicFmt, sName = S.cols.Name;
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                if (isfn(S, s) && Number(sVar.get(s)) === 1 && Number(sFmt.get(s)) > 0) ctx.r2(qs(sName.get(s)), sFmt.get(s));
            }
        }
    },

    "qQ52"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, AT = ctx.tables.AddrTaken;
        if (!F || !S || !AT) return;
        const ADDRN = getAddrIndex(ctx);
        const sFan = S.cols.FanIn, sName = S.cols.Name, sStat = S.cols.IsStatic, sFid = S.cols.FileID;
        const atFid = AT.cols.FileID, atHas = AT.cols.HasSym, atKind = AT.cols.Kind;
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const nm = sName.get(s);
                const list = ADDRN.get(nm);
                if (!isfn(S, s) || Number(sFan.get(s)) !== 0 || !list) continue;
                let n = 0, plain = 0, withsym = false;
                const isStat = Number(sStat.get(s)) !== 0;
                const fid = sFid.get(s);
                for (let j = 0; j < list.length; j++) {
                    const a = list[j];
                    if (isStat && atFid.get(a) !== fid) continue;
                    if (atHas.get(a) === "true") withsym = true;
                    else if (atHas.get(a) === "false") { n++; if (atKind.get(a) === "ref") plain++; }
                }
                if (n && !withsym) ctx.r3(qs(nm), n, plain);
            }
        }
    },

    "qQ55"(ctx) {
        const S = ctx.tables.Symbol, AL = ctx.tables.Alloc;
        if (!S || !AL) return;
        const alSz = AL.cols.SizeExpr, sName = S.cols.Name;
        for (const [s, list] of ctx.HALLOC) {
            for (let i = 0; i < list.length; i++) {
                const e = alSz.get(list[i]) || "";
                if (e.includes("strlen") && !e.includes("+")) ctx.r2(qs(sName.get(s)), qs(e));
            }
        }
    },

    "qQ56"(ctx) {
        const S = ctx.tables.Symbol, HZ = ctx.tables.Hazard;
        if (!S || !HZ) return;
        const sName = S.cols.Name, hCat = HZ.cols.Category, hPat = HZ.cols.Pattern, hN = HZ.cols.N;
        for (const [s, list] of ctx.HHAZ) {
            let o = 0, c = 0;
            for (let i = 0; i < list.length; i++) {
                const h = list[i];
                const cat = hCat.get(h);
                if (cat !== "io" && cat !== "stdio") continue;
                const p = hPat.get(h);
                const cnt = Number(hN.get(h));
                if (Q56_OPEN.has(p)) o += cnt;
                if (Q56_CLOSE.has(p)) c += cnt;
            }
            if (o > c) ctx.r3(qs(sName.get(s)), o, c);
        }
    },

    "qQ62"(ctx) {
        const S = ctx.tables.Symbol, HZ = ctx.tables.Hazard;
        if (!S || !HZ) return;
        const sErr = S.cols.NErrno, sName = S.cols.Name, hCat = HZ.cols.Category, hN = HZ.cols.N;
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            if (!isfn(S, s) || Number(sErr.get(s)) <= 0) continue;
            let n = 0;
            const hz = ctx.HHAZ.get(s);
            if (hz) {
                for (let i = 0; i < hz.length; i++) {
                    const h = hz[i];
                    if (Q62_CATS.has(hCat.get(h))) n += Number(hN.get(h));
                }
            }
            ctx.r3(qs(sName.get(s)), sErr.get(s), n);
        }
    },

    "qQ65"(ctx) {
        const LK = ctx.tables.Lock;
        if (!LK) return;
        const lName = LK.cols.Name, lLine = LK.cols.Line;
        const SEEN = new Set(), AF = new Map(), BF = new Map(), KEYS = new Set();
        for (const [s, list] of ctx.HLOCK) {
            const len = list.length;
            for (let i = 0; i < len; i++) {
                const a = list[i];
                const x = lName.get(a) || "";
                const la = Number(lLine.get(a));
                for (let j = 0; j < len; j++) {
                    if (i === j) continue;
                    const b = list[j];
                    const y = lName.get(b) || "";
                    if (x === y || !(la < Number(lLine.get(b)))) continue;
                    const fwd = x < y ? 1 : 0;
                    const key = fwd ? (x + "\0" + y) : (y + "\0" + x);
                    KEYS.add(key);
                    const sk = key + "\0" + s + "\0" + fwd;
                    if (!SEEN.has(sk)) {
                        SEEN.add(sk);
                        if (fwd) AF.set(key, (AF.get(key) || 0) + 1);
                        else BF.set(key, (BF.get(key) || 0) + 1);
                    }
                }
            }
        }
        for (const key of KEYS) {
            const af = AF.get(key) || 0, bf = BF.get(key) || 0;
            if (af > 0 && bf > 0) {
                const sep = key.indexOf("\0");
                ctx.r4(qs(key.slice(0, sep)), qs(key.slice(sep + 1)), af, bf);
            }
        }
    },

    "qQ67"(ctx) {
        const S = ctx.tables.Symbol, MO = ctx.tables.Memop;
        if (!S || !MO) return;
        const mFn = MO.cols.Fn, mSa = MO.cols.SizeArg, mDst = MO.cols.Dst, sName = S.cols.Name;
        for (const [s, list] of ctx.HMEMOP) {
            for (let i = 0; i < list.length; i++) {
                const m = list[i];
                const fn = mFn.get(m);
                const sa = mSa.get(m) || "";
                if ((fn === "strncpy" || fn === "strncat") && sa.includes("sizeof")) {
                    ctx.r3(qs(sName.get(s)), qs(mDst.get(m)), qs(sa));
                }
            }
        }
    },

    "qQ69"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, AT = ctx.tables.AddrTaken;
        if (!F || !S) return;
        const ADDRN = getAddrIndex(ctx);
        const sStat = S.cols.IsStatic, sFan = S.cols.FanIn, sName = S.cols.Name, sFid = S.cols.FileID;
        const fExt = F.cols.ext, atFid = AT ? AT.cols.FileID : null;
        for (const [f, syms] of ctx.DEF) {
            const isHdr = (fExt.get(f) || "").startsWith("h");
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                if (!isfn(S, s) || Number(sStat.get(s)) !== 1 || Number(sFan.get(s)) !== 0) continue;
                let seen = false;
                const list = ADDRN.get(sName.get(s));
                if (list) {
                    if (isHdr) seen = true;
                    else {
                        const fid = sFid.get(s);
                        for (let j = 0; j < list.length; j++) if (atFid.get(list[j]) === fid) { seen = true; break; }
                    }
                }
                if (!seen) ctx.r1(qs(sName.get(s)));
            }
        }
    },

    "qQ7"(ctx) {
        const F = ctx.tables.File, G = ctx.tables.Global;
        if (!F || !G) return;
        const gConst = G.cols.IsConst, gAtom = G.cols.IsAtomic, gVol = G.cols.IsVolatile, gName = G.cols.Name, gPtr = G.cols.PtrDepth;
        for (const [f, list] of ctx.HGLOBAL) {
            if (istest(F, f)) continue;
            for (let i = 0; i < list.length; i++) {
                const g = list[i];
                if (Number(gConst.get(g)) === 0 && Number(gAtom.get(g)) === 0 && Number(gVol.get(g)) === 0) {
                    ctx.r2(qs(gName.get(g)), gPtr.get(g));
                }
            }
        }
    },

    "qQ70"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol, DC = ctx.tables.Decl;
        if (!F || !S) return;
        const D = new Set();
        if (DC) {
            const dcName = DC.cols.Name;
            for (let k = 0; k < DC.ids.length; k++) D.add(dcName.get(DC.ids[k]));
        }
        const fExt = F.cols.ext, sStat = S.cols.IsStatic, sInl = S.cols.IsInline, sName = S.cols.Name, sFan = S.cols.FanIn;
        for (const [f, syms] of ctx.DEF) {
            if (fExt.get(f) !== "c") continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                if (isfn(S, s) && Number(sStat.get(s)) === 0 && Number(sInl.get(s)) === 0 && !D.has(sName.get(s))) {
                    ctx.r2(qs(sName.get(s)), sFan.get(s));
                }
            }
        }
    },

    "qQ71"(ctx) {
        const F = ctx.tables.File, CF = ctx.tables.Cfg;
        if (!F) return;
        const fExt = F.cols.ext, fPath = F.cols.path;
        const cDir = CF ? CF.cols.Directive : null, cLine = CF ? CF.cols.Line : null;
        for (let k = 0; k < F.ids.length; k++) {
            const f = F.ids[k];
            if (fExt.get(f) !== "h" || !(fPath.get(f) || "").startsWith("src/")) continue;
            let ok = true;
            const cfgs = ctx.HCFG.get(f);
            if (cfgs && CF) {
                for (let i = 0; i < cfgs.length; i++) {
                    const c = cfgs[i];
                    if (cDir.get(c) === "ifndef" && Number(cLine.get(c)) <= 12) ok = false;
                }
            }
            if (ok) {
                const hi = ctx.HIMPORT.get(f), ib = ctx.INCBY.get(f);
                ctx.r3(qs(srel(F, f)), hi ? hi.length : 0, ib ? ib.length : 0);
            }
        }
    },

    "qQ73"(ctx) {
        const S = ctx.tables.Symbol;
        if (!S) return;
        const sName = S.cols.Name, sFid = S.cols.FileID;
        const N = new Map(), SYMS = new Map(), FILEPR = new Map();
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            const nm = sName.get(s) || "";
            const us = nm.indexOf("_");
            if (!isfn(S, s) || us <= 0) continue;
            const pr = nm.slice(0, us + 1);
            const fid = sFid.get(s);
            const fk = fid + "\0" + pr;
            if (!N.has(fk)) {
                let set = FILEPR.get(fid);
                if (!set) { set = []; FILEPR.set(fid, set); }
                set.push(pr);
            }
            N.set(fk, (N.get(fk) || 0) + 1);
            adj_add(SYMS, fk, s);
        }
        for (const [fid, prs] of FILEPR) {
            const K1 = {}, K2 = {}, x = {};
            for (let i = 0; i < prs.length; i++) {
                const idx = String(i + 1);
                x[idx] = prs[i];
                K1[idx] = N.get(fid + "\0" + prs[i]);
                K2[idx] = prs[i];
            }
            const RES = order_by(K1, -1, K2, -1, -1);
            const best = x[RES[0]];
            const bn = N.get(fid + "\0" + best);
            if (bn < 3) continue;
            for (let i = 1; i < RES.length; i++) {
                const list = SYMS.get(fid + "\0" + x[RES[i]]);
                for (let j = 0; j < list.length; j++) ctx.r3(qs(sName.get(list[j])), qs(best), bn);
            }
        }
    },

    "qQ74"(ctx) {
        const F = ctx.tables.File, S = ctx.tables.Symbol;
        if (!F || !S) return;
        const DEFINED = new Set(), TESTDEF = new Set();
        for (const [f, syms] of ctx.DEF) {
            const t = istest(F, f);
            for (let i = 0; i < syms.length; i++) {
                DEFINED.add(syms[i]);
                if (t) TESTDEF.add(syms[i]);
            }
        }
        const sFan = S.cols.FanIn, sTst = S.cols.IsTest, sName = S.cols.Name;
        for (const [f, syms] of ctx.DEF) {
            if (istest(F, f)) continue;
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                if (!isfn(S, s) || Number(sFan.get(s)) < 3 || Number(sTst.get(s)) !== 0) continue;
                let bad = false;
                const callers = ctx.CALLER.get(s);
                if (callers) {
                    for (let j = 0; j < callers.length; j++) {
                        const c = callers[j];
                        if (TESTDEF.has(c) || (Number(sTst.get(c)) === 1 && DEFINED.has(c))) { bad = true; break; }
                    }
                }
                if (!bad) ctx.r2(qs(sName.get(s)), sFan.get(s));
            }
        }
    },

    "dynCloneDensity"(ctx) { clonePairs(ctx, false); },
    "dynDivergentClones"(ctx) { clonePairs(ctx, true); },

    "dynDeadExported"(ctx) {
        const S = ctx.tables.Symbol, AT = ctx.tables.AddrTaken;
        if (!S) return;
        const NAMES = new Set();
        if (AT) {
            const atName = AT.cols.Name;
            for (let k = 0; k < AT.ids.length; k++) NAMES.add(atName.get(AT.ids[k]));
        }
        const sStat = S.cols.IsStatic, sFan = S.cols.FanIn, sName = S.cols.Name;
        for (const syms of ctx.DEF.values()) {
            for (let i = 0; i < syms.length; i++) {
                const s = syms[i];
                const nm = sName.get(s);
                if (isfn(S, s) && Number(sStat.get(s)) === 0 && Number(sFan.get(s)) === 0 && !ctx.HADDR.has(s) && !NAMES.has(nm)) {
                    ctx.r1(qs(nm));
                }
            }
        }
    },

    "dynGodFunctions"(ctx) {
        const S = ctx.tables.Symbol;
        if (!S) return;
        const sSloc = S.cols.Sloc, sCyc = S.cols.Cyclomatic, sName = S.cols.Name;
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            if (isfn(S, s) && Number(sSloc.get(s)) >= 300 && Number(sCyc.get(s)) >= 25) {
                ctx.r3(qs(sName.get(s)), sSloc.get(s), sCyc.get(s));
            }
        }
    },

    "dynLazyStatic"(ctx) {
        const G = ctx.tables.Global;
        if (!G) return;
        const gConst = G.cols.IsConst, gStat = G.cols.IsStatic, gInit = G.cols.HasInit, gName = G.cols.Name;
        for (const list of ctx.HGLOBAL.values()) {
            for (let i = 0; i < list.length; i++) {
                const g = list[i];
                if (Number(gConst.get(g)) === 0 && (Number(gStat.get(g)) === 0 || Number(gInit.get(g)) === 0)) {
                    ctx.r1(qs(gName.get(g)));
                }
            }
        }
    },

    "dynMiddleMen"(ctx) {
        const S = ctx.tables.Symbol;
        if (!S) return;
        const sSloc = S.cols.Sloc, sOut = S.cols.FanOut, sCyc = S.cols.Cyclomatic;
        const sIn = S.cols.FanIn, sStat = S.cols.IsStatic, sName = S.cols.Name;
        for (let k = 0; k < S.ids.length; k++) {
            const s = S.ids[k];
            if (isfn(S, s) && Number(sSloc.get(s)) <= 10 && Number(sOut.get(s)) === 1 && Number(sCyc.get(s)) <= 2 && Number(sIn.get(s)) >= 2 && Number(sStat.get(s)) === 0) {
                ctx.r2(qs(sName.get(s)), sIn.get(s));
            }
        }
    },
};
