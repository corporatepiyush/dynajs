// library: imported by tools/codegraph/cg-lib.js (the AST queries of tools/codegraph/cg-queries.tsv)
import { RoaringBitmap } from "dyna:structures";
import { qs } from "./cg-lib.js";
import { ast_load_store, STORE_QUERIES } from "./cg-q-ast-store.js";

function mapAdd(M, k, v) {
    let arr = M.get(k);
    if (!arr) { arr = []; M.set(k, arr); }
    arr.push(v);
}

function flowAdd(A, from, to) {
    const first = A.FLOW1.get(from);
    if (first === undefined) {
        A.FLOW1.set(from, to);
    } else {
        let more = A.FLOWM.get(from);
        if (!more) { more = [to]; A.FLOWM.set(from, more); }
        else more.push(to);
    }
}

const CLO_RE = /cloexec/i;

function makeBitset() {
    return new Array(16);
}
function bsAdd(bs, id) {
    const c = (id / 100000000) | 0;
    const lo = id - c * 100000000;
    const w = lo >>> 5;
    let a = bs[c];
    if (a === undefined) {
        a = new Uint32Array(Math.max(4096, w + 4096));
        bs[c] = a;
    } else if (w >= a.length) {
        const na = new Uint32Array(Math.max(a.length * 2, w + 4096));
        na.set(a);
        bs[c] = a = na;
    }
    a[w] |= 1 << (lo & 31);
}

export function ast_load(ctx, ids) {
    if (ctx.useStore) { ast_load_store(ctx, ids); return; }
    const AQ = new Set(ids);
    const want = (...names) => {
        for (let i = 0; i < names.length; i++) if (AQ.has(names[i])) return true;
        return false;
    };

    const lbodyCall = want("alloc-churn", "alloc-in-loop", "format-in-loop", "lock-in-loop", "syscall-in-loop");
    const lbody = lbodyCall || want("div-in-loop", "modulo-in-loop");
    const lcond = want("call-in-bound");
    const ptr = want("pointer-chase");
    const loops = lbody || lcond || ptr;
    const divs = want("div-in-loop");
    const mods = want("modulo-in-loop");
    const cio = want("A11", "A12");
    const full = want("fsync-without-fullfsync");
    const gotos = want("goto-loop", "mM22");
    const fd = want("fsync-without-fullfsync", "locale-number-parse", "lock-release-path", "qQ54", "mM22");
    const a11 = want("A11");
    const a12 = want("A12");
    const loc = want("locale-number-parse");
    const rea = want("qQ54");
    const acq = want("lock-release-path");
    const allCalls = lbodyCall || lcond || full || loc || want("A01", "A13", "sort-call");
    const calls = allCalls || a11 || a12 || rea || acq;

    const A = {
        LB: new Map(), LC: new Map(),
        // Compact saved-node table: single Map (id -> slot) + parallel flat arrays
        NM: new Map(),
        NLAB: [], NFID: [], NPRE: [], NPOST: [], NIDX: [], NLINE: [], NNAME: [], NOP: [],
        CLOEXEC: new RoaringBitmap(), FULL: new RoaringBitmap(),
        // Flat parallel arrays for Call nodes
        callId: [], callName: [], callFid: [], callPre: [], callLine: [], callPath: [],
        CBYFID: new Map(),
        LPATH: new Map(), LLINE: new Map(), LFID: new Map(), LPRE: new Map(), LPOST: new Map(),
        LINNER: new RoaringBitmap(), LBYFID: new Map(),
        DIVBY: new Map(), MODBYF: new Map(), DPRE: new Map(),
        HOP: new Map(),
        GPATH: new Map(), GFID: new Map(), GNAME: new Map(), GPRE: new Map(), NGOTO: new Map(),
        LABELS: new Map(), TPRE: new Map(), TLINE: new Map(),
        FDNAME: new Map(), FDPATH: new Map(), FDFID: new Map(), FD: new Map(),
        AWC: [], SOCKC: [], RC: new RoaringBitmap(),
        ARGS: new Map(), ARGI: new Map(),
        ACQ: new RoaringBitmap(), REL: new RoaringBitmap(),
        HK: new Map(), FIRST: new Map(), CANDR: new Map(), KIDS: new Map(), DKIDS: new Map(),
        REFERS: new Map(), FLOW1: new Map(), FLOWM: new Map(), EXITS: new RoaringBitmap(),
    };
    ctx.ast = A;

    const NEED = new RoaringBitmap();
    const NEED2 = new RoaringBitmap();
    const WK = new RoaringBitmap();
    const HDEEP = new RoaringBitmap();

    if (lbody) {
        const idx = ctx.openCsv("rel_LBODY@Ast@Ast");
        if (idx && idx.rowCount > 0) {
            const c0 = idx.column(0, "i32"), c1 = idx.column(1, "i32");
            for (let i = 0; i < c0.length; i++) { mapAdd(A.LB, c0[i], c1[i]); NEED.add(c1[i]); }
        }
    }
    if (lcond) {
        const idx = ctx.openCsv("rel_LCOND@Ast@Ast");
        if (idx && idx.rowCount > 0) {
            const c0 = idx.column(0, "i32"), c1 = idx.column(1, "i32");
            for (let i = 0; i < c0.length; i++) { mapAdd(A.LC, c0[i], c1[i]); NEED.add(c1[i]); }
        }
    }

    const astIdx = ctx.openCsv("node_Ast");
    const nAst = astIdx ? astIdx.rowCount : 0;
    const astIds = nAst > 0 ? astIdx.column(0, "i32") : null;
    const asgSet = new RoaringBitmap();
    const hopSet = new RoaringBitmap();

    // Label classification cache: lab -> packed (kind | (deep << 4))
    // kind: 0=none, 1=Ident, 2=Call, 3=Binary, 4=Assign, 5=InitDecl, 6=Goto, 7=Label, 8=FuncDef, 9=Loop, 10=LoopInner
    const labCache = new Map();
    function classifyLab(lab) {
        let v = labCache.get(lab);
        if (v !== undefined) return v;
        let k = 0;
        let dp = 0;
        if (ptr && (lab === "Ast;Member" || lab === "Ast;Index" || lab === "Ast;PointerDeclarator" || lab === "Ast;Ternary")) dp = 16;
        if (lab === "Ast;Ident") { if (cio || full) k = 1; }
        else if (lab === "Ast;Call") { if (calls) k = 2; }
        else if (lab === "Ast;Binary") { if (divs || mods) k = 3; }
        else if (lab === "Ast;Assign") { if (divs || mods || rea || ptr) k = 4; }
        else if (lab === "Ast;InitDeclarator") { if (ptr) k = 5; }
        else if (lab === "Ast;Goto;Stmt") { if (gotos) k = 6; }
        else if (lab === "Ast;Label;Stmt") { if (gotos) k = 7; }
        else if (lab === "Ast;FuncDef") { if (fd) k = 8; }
        else if (loops && lab.includes(";Loop")) k = lab.includes(";Inner") ? 10 : 9;
        v = k | dp;
        labCache.set(lab, v);
        return v;
    }

    // Intern label strings for saved nodes
    const labIntern = new Map();
    function saveNodeFromIdx(id, idx, r) {
        const row = idx.row(r);
        const rawLab = row[1];
        let ilab = labIntern.get(rawLab);
        if (ilab === undefined) { ilab = rawLab; labIntern.set(rawLab, rawLab); }
        const fidStr = row[2];
        const fid = fidStr !== "" ? +fidStr : 0;
        const slot = A.NLAB.length;
        A.NM.set(id, slot);
        A.NLAB.push(ilab);
        A.NFID.push(fid);
        A.NPRE.push(+row[3]);
        A.NPOST.push(+row[4]);
        A.NIDX.push(+row[7]);
        A.NLINE.push(row[8]);
        A.NNAME.push(row[10]);
        A.NOP.push(row[11]);
    }

    if (nAst > 0) {
        const callId = A.callId, callName = A.callName, callFid = A.callFid;
        const callPre = A.callPre, callLine = A.callLine, callPath = A.callPath;
        for (let r = 0; r < nAst; r++) {
            const lab = astIdx.get(r, 1);
            let cls = labCache.get(lab);
            if (cls === undefined) cls = classifyLab(lab);
            if (cls === 0) continue;
            const k = cls & 15;
            const dp = cls & 16;
            if (k === 1) { // Ident
                const nm = astIdx.get(r, 10);
                if (nm.length >= 7) {
                    const hitClo = cio && (nm.indexOf("x") >= 0 || nm.indexOf("X") >= 0) && CLO_RE.test(nm);
                    const hitFull = full && nm.length === 11 && nm === "F_FULLFSYNC";
                    if (hitClo || hitFull) {
                        const fidStr = astIdx.get(r, 2);
                        if (fidStr !== "") {
                            const fid = +fidStr;
                            if (hitClo) A.CLOEXEC.add(fid);
                            if (hitFull) A.FULL.add(fid);
                        }
                    }
                }
                continue;
            }
            if (k === 3) { // Binary
                const op = astIdx.get(r, 11);
                if (op !== "/" && op !== "/=" && op !== "%" && op !== "%=") continue;
                const fidStr = astIdx.get(r, 2);
                if (fidStr === "") continue;
                const id = astIds[r];
                const fid = +fidStr;
                const pre = +astIdx.get(r, 3);
                if (divs && (op === "/" || op === "/=")) { mapAdd(A.DIVBY, fid, id); A.DPRE.set(id, pre); WK.add(id); }
                if (mods && (op === "%" || op === "%=")) { mapAdd(A.MODBYF, fid, id); A.DPRE.set(id, pre); WK.add(id); }
                continue;
            }
            const id = astIds[r];
            if (dp) HDEEP.add(id);
            if (k === 0) continue;
            if (k === 2) { // Call
                if (!allCalls) {
                    const nm = astIdx.get(r, 10);
                    const keep =
                        (a11 && (nm === "open" || nm === "openat")) ||
                        (a12 && (nm === "socket" || nm === "accept" || nm === "pipe" || nm === "socketpair")) ||
                        (rea && nm.indexOf("realloc") >= 0) ||
                        (acq && (nm === "pthread_mutex_lock" || nm === "dyn_mutex_lock" || nm === "pthread_mutex_unlock" || nm === "dyn_mutex_unlock"));
                    if (!keep) continue;
                }
                const row = astIdx.row(r);
                const fidStr = row[2];
                const fid = fidStr !== "" ? +fidStr : 0;
                const ci = callId.length;
                callId.push(id);
                callName.push(row[10]);
                callFid.push(fid);
                callPre.push(+row[3]);
                callLine.push(row[8]);
                callPath.push(row[12]);
                if (lcond && fid > 0) mapAdd(A.CBYFID, fid, ci);
            } else if (k === 9 || k === 10) { // Loop
                const row = astIdx.row(r);
                const fidStr = row[2];
                const fid = fidStr !== "" ? +fidStr : 0;
                A.LPATH.set(id, row[12]);
                A.LLINE.set(id, row[8]);
                A.LFID.set(id, fid);
                A.LPRE.set(id, +row[3]);
                A.LPOST.set(id, +row[4]);
                if (k === 10) A.LINNER.add(id);
                if (fid > 0) mapAdd(A.LBYFID, fid, id);
            } else if (k === 4) { // Assign
                const fidStr = astIdx.get(r, 2);
                if (fidStr !== "") {
                    const fid = +fidStr;
                    if (fid > 0) {
                        const op = astIdx.get(r, 11);
                        if (rea) asgSet.add(id);
                        if ((divs && (op === "/" || op === "/=")) || (mods && (op === "%" || op === "%=")) || (ptr && op === "=")) {
                            const pre = +astIdx.get(r, 3);
                            if (divs && (op === "/" || op === "/=")) { mapAdd(A.DIVBY, fid, id); A.DPRE.set(id, pre); WK.add(id); }
                            if (mods && (op === "%" || op === "%=")) { mapAdd(A.MODBYF, fid, id); A.DPRE.set(id, pre); WK.add(id); }
                            if (ptr && op === "=") { A.HOP.set(id, [fid, pre]); hopSet.add(id); }
                        }
                    }
                }
            } else if (k === 5) { // InitDeclarator
                const fidStr = astIdx.get(r, 2);
                if (fidStr !== "") {
                    const fid = +fidStr;
                    if (fid > 0) {
                        A.HOP.set(id, [fid, +astIdx.get(r, 3)]);
                        hopSet.add(id);
                    }
                }
            } else if (k === 6) { // Goto;Stmt
                const row = astIdx.row(r);
                const fidStr = row[2];
                const fid = fidStr !== "" ? +fidStr : 0;
                const pre = +row[3];
                A.GPATH.set(id, row[12]);
                A.GFID.set(id, fid);
                A.GNAME.set(id, row[10]);
                A.GPRE.set(id, pre);
                if (fid > 0 && pre >= 0) A.NGOTO.set(fid, (A.NGOTO.get(fid) || 0) + 1);
            } else if (k === 7) { // Label;Stmt
                const fidStr = astIdx.get(r, 2);
                if (fidStr !== "") {
                    const fid = +fidStr;
                    const nm = astIdx.get(r, 10);
                    if (fid > 0 && nm !== "") {
                        mapAdd(A.LABELS, fid + "\0" + nm, id);
                        A.TPRE.set(id, +astIdx.get(r, 3));
                        A.TLINE.set(id, astIdx.get(r, 8));
                    }
                }
            } else if (k === 8) { // FuncDef
                const row = astIdx.row(r);
                const fidStr = row[2];
                const fid = fidStr !== "" ? +fidStr : 0;
                A.FDNAME.set(id, row[10]);
                A.FDPATH.set(id, row[12]);
                A.FDFID.set(id, fid);
                if (fid > 0) mapAdd(A.FD, fid, id);
            }
        }
    }

    const WARG = new RoaringBitmap();
    const awcSet = new RoaringBitmap();
    const LOCKC_ACQ = new RoaringBitmap();
    const LOCKC_REL = new RoaringBitmap();
    const rcSet = new Set();
    let minRc = 0x7fffffff, maxRc = 0;
    const nCalls = A.callId.length;
    for (let i = 0; i < nCalls; i++) {
        const name = A.callName[i];
        if (a11 && (name === "open" || name === "openat") && A.callPath[i].startsWith("src/")) {
            const c = A.callId[i]; WARG.add(c); awcSet.add(c); A.AWC.push(i);
        }
        if (a12 && (name === "socket" || name === "accept" || name === "pipe" || name === "socketpair")) {
            const path = A.callPath[i];
            if (path.startsWith("src/") && !path.startsWith("src/fuzz/")) { WK.add(A.callId[i]); A.SOCKC.push(i); }
        }
        if (loc && name.endsWith("scanf") && /^v?f?s?scanf$/.test(name)) WARG.add(A.callId[i]);
        if (rea && name.indexOf("realloc") >= 0 && /^[A-Za-z0-9_]*realloc[A-Za-z0-9_]*$/.test(name)) {
            const c = A.callId[i]; WARG.add(c); A.RC.add(c); rcSet.add(c);
            if (c < minRc) minRc = c;
            if (c > maxRc) maxRc = c;
        }
        if (acq && (name === "pthread_mutex_lock" || name === "dyn_mutex_lock")) LOCKC_ACQ.add(A.callId[i]);
        if (acq && (name === "pthread_mutex_unlock" || name === "dyn_mutex_unlock")) LOCKC_REL.add(A.callId[i]);
    }

    const DESC = new RoaringBitmap();
    if ((a11 || loc || rea) && WARG.size > 0) {
        const idx = ctx.openCsv("rel_ARG@Ast@Ast");
        if (idx && idx.rowCount > 0) {
            const c0 = idx.column(0, "i32"), c1 = idx.column(1, "i32"), c2 = idx.column(2, "i32");
            for (let i = 0; i < c0.length; i++) {
                const k = c0[i];
                if (!WARG.has(k)) continue;
                const v = c1[i];
                mapAdd(A.ARGS, k, v);
                A.ARGI.set(v, c2[i]);
                NEED2.add(v);
                if (awcSet.has(k)) DESC.add(v);
            }
        }
    }

    if (acq && (LOCKC_ACQ.size > 0 || LOCKC_REL.size > 0)) {
        const idx = ctx.openCsv("rel_DOES@Ast@Ast");
        if (idx && idx.rowCount > 0) {
            const c0 = idx.column(0, "i32"), c1 = idx.column(1, "i32");
            for (let i = 0; i < c0.length; i++) {
                const target = c1[i];
                if (LOCKC_ACQ.has(target)) { A.ACQ.add(c0[i]); NEED2.add(c0[i]); }
                else if (LOCKC_REL.has(target)) A.REL.add(c0[i]);
            }
        }
    }

    if (ptr) {
        const SPAN = new Map();
        for (const [c] of A.LPRE) mapAdd(SPAN, A.LFID.get(c), c);
        for (const [a, ha] of A.HOP) {
            const list = SPAN.get(ha[0]);
            let ok = false;
            if (list) {
                const pre = ha[1];
                for (let i = 0; i < list.length; i++) {
                    const l = list[i];
                    if (A.LPRE.get(l) < pre && A.LPOST.get(l) >= pre) { ok = true; break; }
                }
            }
            if (!ok) { A.HOP.delete(a); hopSet.delete(a); }
        }
    }

    if (DESC.size > 0 || WK.size > 0 || (ptr && hopSet.size > 0) || (rea && rcSet.size > 0)) {
        const childIdx = ctx.openCsv("rel_CHILD@Ast@Ast");
        if (childIdx && childIdx.rowCount > 0) {
            const INT_BS = makeBitset();
            const hasHop = hopSet.size > 0;
            const hasWk = WK.size > 0;
            const hasDesc = DESC.size > 0;
            const hasRc = rcSet.size > 0;
            if (hasHop) for (const id of hopSet) bsAdd(INT_BS, id);
            if (hasWk) for (const id of WK) bsAdd(INT_BS, id);
            if (hasDesc) for (const id of DESC) bsAdd(INT_BS, id);
            const H1 = new RoaringBitmap();
            const H2 = new RoaringBitmap();
            const c0 = childIdx.column(0, "i32");
            const c1 = childIdx.column(1, "i32");
            const nChild = c0.length;
            const hasInt = hasHop || hasWk || hasDesc;
            for (let i = 0; i < nChild; i++) {
                const p = c0[i];
                const ch = c1[i];
                if (hasRc && ch >= minRc && ch <= maxRc && rcSet.has(ch) && asgSet.has(p)) {
                    A.CANDR.set(p, ch);
                }
                if (!hasInt) continue;
                const pc = (p / 100000000) | 0;
                const pa = INT_BS[pc];
                if (pa === undefined) continue;
                const plo = p - pc * 100000000;
                if ((pa[plo >>> 5] & (1 << (plo & 31))) === 0) continue;
                if (hasHop) {
                    if (hopSet.has(p)) {
                        mapAdd(A.HK, p, ch);
                        if (HDEEP.has(ch)) { H1.add(ch); bsAdd(INT_BS, ch); }
                        NEED2.add(ch);
                    } else if (H1.has(p)) {
                        mapAdd(A.HK, p, ch);
                        if (HDEEP.has(ch)) { H2.add(ch); bsAdd(INT_BS, ch); }
                        NEED2.add(ch);
                    } else if (H2.has(p)) {
                        mapAdd(A.HK, p, ch);
                        NEED2.add(ch);
                    }
                }
                if (hasWk && WK.has(p)) { mapAdd(A.KIDS, p, ch); NEED2.add(ch); }
                if (hasDesc && DESC.has(p)) {
                    mapAdd(A.DKIDS, p, ch);
                    DESC.add(ch);
                    bsAdd(INT_BS, ch);
                    NEED2.add(ch);
                }
            }
            if (A.CANDR.size > 0) {
                let minC = 0x7fffffff, maxC = 0;
                for (const a of A.CANDR.keys()) { if (a < minC) minC = a; if (a > maxC) maxC = a; }
                let rem = A.CANDR.size;
                for (let i = 0; i < nChild; i++) {
                    const p = c0[i];
                    if (p >= minC && p <= maxC && A.CANDR.has(p) && !A.FIRST.has(p)) {
                        A.FIRST.set(p, c1[i]);
                        if (--rem === 0) break;
                    }
                }
            }
        }
    }

    for (const [a, rc] of A.CANDR) {
        NEED2.add(a);
        NEED2.add(A.FIRST.get(a));
        NEED2.add(rc);
    }
    NEED2.or(NEED);

    if (NEED2.size > 0 && nAst > 0) {
        const minN2 = NEED2.min();
        const maxN2 = NEED2.max();
        const N2_BS = makeBitset();
        for (const id of NEED2) bsAdd(N2_BS, id);
        for (let r = 0; r < nAst; r++) {
            const id = astIds[r];
            if (id < minN2 || id > maxN2) continue;
            const c = (id / 100000000) | 0;
            const a = N2_BS[c];
            if (a === undefined) continue;
            const lo = id - c * 100000000;
            if ((a[lo >>> 5] & (1 << (lo & 31))) === 0) continue;
            saveNodeFromIdx(id, astIdx, r);
        }
    }

    const REFW = new RoaringBitmap();
    if (a12) {
        for (let i = 0; i < A.SOCKC.length; i++) {
            const c = A.callId[A.SOCKC[i]];
            const kids = A.KIDS.get(c);
            if (kids) for (let j = 0; j < kids.length; j++) {
                const slot = A.NM.get(kids[j]);
                if (slot !== undefined && A.NIDX[slot] === 0) REFW.add(kids[j]);
            }
        }
    }
    if (rea) {
        for (const a of A.CANDR.keys()) {
            const f = A.FIRST.get(a);
            const slot = A.NM.get(f);
            if (slot !== undefined && A.NIDX[slot] === 0 && isLabSlot(A, slot, "Ident")) REFW.add(f);
        }
        for (const c of A.RC) {
            const args = A.ARGS.get(c);
            if (args) for (let i = 0; i < args.length; i++) {
                if (A.ARGI.get(args[i]) === 0 && isLab(A, args[i], "Ident")) REFW.add(args[i]);
            }
        }
    }
    if (REFW.size > 0) {
        const idx = ctx.openCsv("rel_REFERS@Ast@Ast");
        if (idx && idx.rowCount > 0) {
            const c0 = idx.column(0, "i32"), c1 = idx.column(1, "i32");
            for (let i = 0; i < c0.length; i++) if (REFW.has(c0[i])) mapAdd(A.REFERS, c0[i], c1[i]);
        }
    }
    if (acq && A.ACQ.size > 0) {
        const f1 = ctx.openCsv("rel_FLOW@Ast@Ast");
        if (f1 && f1.rowCount > 0) {
            const c0 = f1.column(0, "i32"), c1 = f1.column(1, "i32");
            for (let i = 0; i < c0.length; i++) flowAdd(A, c0[i], c1[i]);
        }
        const f2 = ctx.openCsv("rel_FLOW@Ast@Exit");
        if (f2 && f2.rowCount > 0) {
            const c0 = f2.column(0, "i32"), c1 = f2.column(1, "i32");
            for (let i = 0; i < c0.length; i++) { flowAdd(A, c0[i], c1[i]); A.EXITS.add(c1[i]); }
        }
    }
}

function isLabSlot(A, slot, l) {
    const lab = A.NLAB[slot];
    return lab !== undefined && (";" + lab + ";").includes(";" + l + ";");
}
function isLab(A, id, l) {
    const slot = A.NM.get(id);
    return slot !== undefined && isLabSlot(A, slot, l);
}

function emitSites(ctx, SITES) {
    for (const k of SITES) ctx.row(qs(k));
}

function callSites(ctx, re) {
    const A = ctx.ast;
    const SITES = new Set();
    const R = new Map();
    const names = A.callName, paths = A.callPath, lines = A.callLine;
    for (let i = 0; i < names.length; i++) {
        const p = paths[i];
        if (!p.startsWith("src/")) continue;
        const nm = names[i];
        let hit = R.get(nm);
        if (hit === undefined) { hit = re.test(nm); R.set(nm, hit); }
        if (hit) SITES.add(p + ":" + lines[i]);
    }
    emitSites(ctx, SITES);
}

function subHas(A, x, prefix, exact) {
    const slot = A.NM.get(x);
    const nm = slot !== undefined ? A.NNAME[slot] : "";
    if (prefix !== "" && nm.startsWith(prefix)) return true;
    if (exact !== "" && nm === exact) return true;
    const kids = A.DKIDS.get(x);
    if (kids) {
        for (let i = 0; i < kids.length; i++) if (subHas(A, kids[i], prefix, exact)) return true;
    }
    return false;
}

function noCloexec(A, fid) {
    return fid === 0 || !A.CLOEXEC.has(fid);
}

function matchCalls(A, re) {
    const M = new Map();
    const R = new Map();
    const names = A.callName, fids = A.callFid, pres = A.callPre;
    for (let i = 0; i < names.length; i++) {
        const nm = names[i];
        let hit = R.get(nm);
        if (hit === undefined) { hit = re.test(nm); R.set(nm, hit); }
        if (hit) {
            const fid = fids[i];
            if (fid > 0) mapAdd(M, fid, pres[i]);
        }
    }
    return M;
}

function rangeHas(A, b, M) {
    const slot = A.NM.get(b);
    if (slot === undefined) return false;
    const list = M.get(A.NFID[slot]);
    if (!list) return false;
    const pre = A.NPRE[slot], post = A.NPOST[slot];
    for (let i = 0; i < list.length; i++) {
        const cp = list[i];
        if (cp >= pre && cp <= post) return true;
    }
    return false;
}

function loopCall(ctx, inner, re, re2) {
    const A = ctx.ast;
    const SITES = new Set();
    const M1 = matchCalls(A, re);
    const M2 = re2 ? matchCalls(A, re2) : null;
    for (const [l, bodies] of A.LB) {
        const lp = A.LPATH.get(l);
        if (!lp || !lp.startsWith("src/") || (inner && !A.LINNER.has(l))) continue;
        for (let i = 0; i < bodies.length; i++) {
            const b = bodies[i];
            if (rangeHas(A, b, M1) && (!M2 || rangeHas(A, b, M2))) SITES.add(lp + ":" + A.LLINE.get(l));
        }
    }
    emitSites(ctx, SITES);
}

const POW2 = new Set(["1", "2", "4", "8", "16", "32", "64", "128", "256", "512", "1024", "4096"]);

function divHit(A, d) {
    const kids = A.KIDS.get(d);
    if (!kids) return false;
    for (let i = 0; i < kids.length; i++) {
        const slot = A.NM.get(kids[i]);
        if (slot !== undefined && A.NIDX[slot] === 1 && (isLabSlot(A, slot, "Ident") || isLabSlot(A, slot, "Member")) && !/^[A-Z][A-Z0-9_]+$/.test(A.NNAME[slot])) return true;
    }
    return false;
}

function modHit(A, d) {
    const kids = A.KIDS.get(d);
    if (!kids) return false;
    for (let i = 0; i < kids.length; i++) {
        const slot = A.NM.get(kids[i]);
        if (slot !== undefined && A.NIDX[slot] === 1 && !(isLabSlot(A, slot, "NumLit") && POW2.has(A.NNAME[slot])) && !isLabSlot(A, slot, "SizeofT")) return true;
    }
    return false;
}

function arithLoop(ctx, BY, inner, hitFn) {
    const A = ctx.ast;
    const SITES = new Set();
    for (const [l, bodies] of A.LB) {
        const lp = A.LPATH.get(l);
        if (!lp || !lp.startsWith("src/") || (inner && !A.LINNER.has(l))) continue;
        for (let i = 0; i < bodies.length; i++) {
            const slot = A.NM.get(bodies[i]);
            if (slot === undefined) continue;
            const fid = A.NFID[slot];
            if (!fid) continue;
            const list = BY.get(fid);
            if (!list) continue;
            const pre = A.NPRE[slot], post = A.NPOST[slot];
            for (let j = 0; j < list.length; j++) {
                const d = list[j];
                const dp = A.DPRE.get(d);
                if (dp >= pre && dp <= post && hitFn(A, d)) { SITES.add(lp + ":" + A.LLINE.get(l)); break; }
            }
        }
    }
    emitSites(ctx, SITES);
}

function reachesExit(A, a) {
    const Q = [a];
    const SEEN = new RoaringBitmap();
    const F1 = A.FLOW1, FM = A.FLOWM, REL = A.REL, EXITS = A.EXITS;
    for (let head = 0; head < Q.length; head++) {
        const x = Q[head];
        const y0 = F1.get(x);
        if (y0 === undefined) continue;
        if (!REL.has(y0)) {
            if (EXITS.has(y0)) return true;
            if (!SEEN.has(y0)) { SEEN.add(y0); Q.push(y0); }
        }
        const more = FM.get(x);
        if (more) {
            for (let i = 0; i < more.length; i++) {
                const y = more[i];
                if (REL.has(y)) continue;
                if (EXITS.has(y)) return true;
                if (!SEEN.has(y)) { SEEN.add(y); Q.push(y); }
            }
        }
    }
    return false;
}

function hopChild(A, x, idx) {
    const kids = A.HK.get(x);
    if (!kids) return 0;
    for (let i = 0; i < kids.length; i++) {
        const slot = A.NM.get(kids[i]);
        if (slot !== undefined && A.NIDX[slot] === idx) return kids[i];
    }
    return 0;
}
function hopArrowOf(A, x, name) {
    if (x === 0) return false;
    const slot = A.NM.get(x);
    if (slot === undefined || !isLabSlot(A, slot, "Member") || A.NOP[slot] !== "->") return false;
    const y = hopChild(A, x, 0);
    if (y === 0) return false;
    const ys = A.NM.get(y);
    return ys !== undefined && isLabSlot(A, ys, "Ident") && A.NNAME[ys] === name;
}
function hopIndexOf(A, x, name) {
    if (x !== 0) {
        const xs = A.NM.get(x);
        if (xs !== undefined && isLabSlot(A, xs, "Member") && A.NOP[xs] === ".") x = hopChild(A, x, 0);
    }
    if (x === 0 || !isLab(A, x, "Index")) return false;
    const y = hopChild(A, x, 1);
    if (y === 0) return false;
    const ys = A.NM.get(y);
    return ys !== undefined && isLabSlot(A, ys, "Ident") && A.NNAME[ys] === name;
}
function hopName(A, x) {
    const slot = A.NM.get(x);
    if (slot === undefined) return "";
    if (isLabSlot(A, slot, "Ident")) return A.NNAME[slot];
    if (!isLabSlot(A, slot, "PointerDeclarator")) return "";
    const kids = A.HK.get(x);
    if (kids) {
        for (let i = 0; i < kids.length; i++) {
            const ks = A.NM.get(kids[i]);
            if (ks !== undefined && isLabSlot(A, ks, "Ident")) return A.NNAME[ks];
        }
    }
    return "";
}
function hopSite(A, SITES, fid, pre) {
    const list = A.LBYFID.get(fid);
    if (!list) return;
    for (let k = 0; k < list.length; k++) {
        const l = list[k];
        if (A.LPRE.get(l) < pre && A.LPOST.get(l) >= pre && A.LPATH.get(l).startsWith("src/")) {
            SITES.add(A.LPATH.get(l) + ":" + A.LLINE.get(l));
        }
    }
}

const CSV_QUERIES = {
    "A01"(ctx) { callSites(ctx, /^(?:alloca|__builtin_alloca)$/); },
    "A13"(ctx) { callSites(ctx, /^(?:localtime|gmtime|ctime|asctime|getpwnam|getpwuid|getgrnam|getgrgid|gethostbyname|gethostbyaddr|inet_ntoa|ttyname|getlogin)$/); },
    "sort-call"(ctx) { callSites(ctx, /^[A-Za-z0-9_]*qsort[A-Za-z0-9_]*$/); },

    "A11"(ctx) {
        const A = ctx.ast;
        const SITES = new Set();
        for (let i = 0; i < A.AWC.length; i++) {
            const ci = A.AWC[i];
            const c = A.callId[ci];
            let any = false, clo = false;
            const args = A.ARGS.get(c);
            if (args) {
                for (let j = 0; j < args.length; j++) {
                    if (subHas(A, args[j], "O_", "")) any = true;
                    if (subHas(A, args[j], "", "O_CLOEXEC")) clo = true;
                }
            }
            if (any && !clo && noCloexec(A, A.callFid[ci])) SITES.add(A.callPath[ci] + ":" + A.callLine[ci]);
        }
        emitSites(ctx, SITES);
    },

    "A12"(ctx) {
        const A = ctx.ast;
        const SITES = new Set();
        for (let i = 0; i < A.SOCKC.length; i++) {
            const ci = A.SOCKC[i];
            const c = A.callId[ci];
            let bound = false;
            const kids = A.KIDS.get(c);
            if (kids) {
                for (let j = 0; j < kids.length; j++) {
                    const k = kids[j];
                    const ks = A.NM.get(k);
                    if (ks !== undefined && A.NIDX[ks] === 0 && A.REFERS.has(k)) bound = true;
                }
            }
            if (!bound && noCloexec(A, A.callFid[ci])) SITES.add(A.callPath[ci] + ":" + A.callLine[ci]);
        }
        emitSites(ctx, SITES);
    },

    "alloc-churn"(ctx) { loopCall(ctx, false, /^[A-Za-z0-9_]*(?:malloc|calloc|mallocz|strdup|strndup|_alloc)[A-Za-z0-9_]*$/, /^[A-Za-z0-9_]*free[A-Za-z0-9_]*$/); },
    "alloc-in-loop"(ctx) { loopCall(ctx, true, /^[A-Za-z0-9_]*(?:malloc|calloc|realloc|mallocz|strdup|strndup|_alloc)[A-Za-z0-9_]*$/, null); },
    "format-in-loop"(ctx) { loopCall(ctx, false, /^[A-Za-z0-9_]*printf$/, null); },
    "lock-in-loop"(ctx) { loopCall(ctx, false, /^(?:[A-Za-z0-9_]*mutex_lock|[A-Za-z0-9_]*rwlock_[A-Za-z0-9_]*lock|[A-Za-z0-9_]*spin_lock|[A-Za-z0-9_]*Lock[A-Za-z0-9_]*Mutex|[A-Za-z0-9_]+_lock|atomic_fetch_[A-Za-z0-9_]+|atomic_exchange[A-Za-z0-9_]*|atomic_compare_exchange[A-Za-z0-9_]*|__atomic_fetch_[A-Za-z0-9_]+|__atomic_[A-Za-z0-9_]*exchange[A-Za-z0-9_]*|__sync_[A-Za-z0-9_]+|__c11_atomic_(?:fetch|exchange|compare)[A-Za-z0-9_]*)$/, null); },
    "syscall-in-loop"(ctx) { loopCall(ctx, false, /^(?:read|write|pread|pwrite|readv|writev|send|recv|sendto|recvfrom|sendmsg|recvmsg|sendmmsg|clock_gettime|gettimeofday|time|getpid|gettid|stat|fstat|lstat|lseek|fsync|fdatasync|fcntl|ioctl|epoll_ctl|kevent|poll|select|open|openat|close|access|mmap|munmap|mprotect|getrusage|sched_yield|nanosleep|usleep|getenv|sysconf|mach_absolute_time)$/, null); },

    "call-in-bound"(ctx) {
        const A = ctx.ast;
        const SITES = new Set();
        const callPre = A.callPre, callName = A.callName;
        for (const [l, conds] of A.LC) {
            const lp = A.LPATH.get(l);
            if (!lp || !lp.startsWith("src/")) continue;
            for (let i = 0; i < conds.length; i++) {
                const slot = A.NM.get(conds[i]);
                if (slot === undefined) continue;
                const fid = A.NFID[slot];
                if (!fid) continue;
                const calls = A.CBYFID.get(fid);
                if (!calls) continue;
                const pre = A.NPRE[slot], post = A.NPOST[slot];
                for (let j = 0; j < calls.length; j++) {
                    const ci = calls[j];
                    const cp = callPre[ci];
                    if (cp >= pre && cp <= post) {
                        const nm = callName[ci];
                        if (nm !== "" && !/^[A-Z][A-Z0-9_]+$/.test(nm) && nm !== "likely" && nm !== "unlikely") {
                            SITES.add(lp + ":" + A.LLINE.get(l));
                            break;
                        }
                    }
                }
            }
        }
        emitSites(ctx, SITES);
    },

    "div-in-loop"(ctx) { arithLoop(ctx, ctx.ast.DIVBY, true, divHit); },
    "modulo-in-loop"(ctx) { arithLoop(ctx, ctx.ast.MODBYF, false, modHit); },

    "goto-loop"(ctx) {
        const A = ctx.ast;
        const SITES = new Set();
        for (const [g, gp] of A.GPATH) {
            const fid = A.GFID.get(g), nm = A.GNAME.get(g);
            if (!gp.startsWith("src/") || fid === 0 || nm === "") continue;
            const list = A.LABELS.get(fid + "\0" + nm);
            if (!list) continue;
            const gpre = A.GPRE.get(g);
            for (let i = 0; i < list.length; i++) {
                const t = list[i];
                if (A.TPRE.get(t) < gpre) SITES.add(gp + ":" + A.TLINE.get(t));
            }
        }
        emitSites(ctx, SITES);
    },

    "mM22"(ctx) {
        const A = ctx.ast;
        const S = ctx.tables.Symbol;
        if (!S) return;
        const sName = S.cols.Name, sNGotos = S.cols.NGotos;
        for (const [s, bodies] of ctx.BODY) {
            for (let i = 0; i < bodies.length; i++) {
                const f = Number(bodies[i]);
                if (A.FDNAME.has(f) && Number(sNGotos.get(s)) > 3) {
                    const ffid = A.FDFID.get(f);
                    ctx.r2(qs(sName.get(s)), A.NGOTO.get(ffid) || 0);
                }
            }
        }
    },

    "fsync-without-fullfsync"(ctx) {
        const A = ctx.ast;
        const N = new Map();
        const names = A.callName, fids = A.callFid;
        for (let i = 0; i < names.length; i++) {
            const nm = names[i];
            if (nm === "fsync" || nm === "fdatasync") {
                const fid = fids[i];
                if (fid > 0) N.set(fid, (N.get(fid) || 0) + 1);
            }
        }
        for (const [fid, cnt] of N) {
            if (A.FULL.has(fid)) continue;
            const list = A.FD.get(fid);
            if (list) for (let i = 0; i < list.length; i++) ctx.r2(qs(A.FDNAME.get(list[i])), cnt);
        }
    },

    "locale-number-parse"(ctx) {
        const A = ctx.ast;
        const N = new Map();
        const fmtArg = (c) => {
            const args = A.ARGS.get(c);
            if (!args) return false;
            for (let i = 0; i < args.length; i++) {
                const slot = A.NM.get(args[i]);
                if (slot !== undefined && isLabSlot(A, slot, "StrLit") && /%[0-9*]*l?L?[fFeEgGaA]/.test(A.NNAME[slot])) return true;
            }
            return false;
        };
        const ids = A.callId, names = A.callName, fids = A.callFid;
        for (let i = 0; i < names.length; i++) {
            const fid = fids[i];
            if (fid === 0) continue;
            const nm = names[i];
            if (nm === "strtod" || nm === "strtof" || nm === "strtold" || nm === "atof" || (/^v?f?s?scanf$/.test(nm) && fmtArg(ids[i]))) {
                const fds = A.FD.get(fid);
                if (fds) for (let j = 0; j < fds.length; j++) N.set(fds[j], (N.get(fds[j]) || 0) + 1);
            }
        }
        for (const [f, cnt] of N) ctx.r2(qs(A.FDNAME.get(f)), cnt);
    },

    "lock-release-path"(ctx) {
        const A = ctx.ast;
        const OUT = new Set();
        for (const a of A.ACQ) {
            const slot = A.NM.get(a);
            if (slot === undefined) continue;
            const fid = A.NFID[slot];
            const fds = A.FD.get(fid);
            if (!fid || !fds || !reachesExit(A, a)) continue;
            const line = A.NLINE[slot];
            for (let i = 0; i < fds.length; i++) {
                const f = fds[i];
                OUT.add("[" + qs(A.FDNAME.get(f)) + ", " + qs(A.FDPATH.get(f)) + ", " + line + "]");
            }
        }
        for (const k of OUT) ctx.row(k);
    },

    "pointer-chase"(ctx) {
        const A = ctx.ast;
        const SITES = new Set();
        const STEP = new Map();
        const BACK = new Map();
        for (const [a, P] of A.HOP) {
            const kids = A.HK.get(a);
            if (!kids || kids.length < 2) continue;
            const lhs = kids[0], rhs = kids[kids.length - 1];
            const name = hopName(A, lhs);
            if (name === "") continue;
            let hit = hopArrowOf(A, rhs, name) || hopIndexOf(A, rhs, name);
            const rs = A.NM.get(rhs);
            if (!hit && (rs === undefined || (!isLabSlot(A, rs, "Member") && !isLabSlot(A, rs, "Call") && !isLabSlot(A, rs, "Binary")))) {
                const rkids = A.HK.get(rhs);
                if (rkids) for (let i = 0; i < rkids.length; i++) if (hopArrowOf(A, rkids[i], name)) hit = true;
            }
            if (hit) hopSite(A, SITES, P[0], P[1]);
            if (rs !== undefined) {
                if (isLabSlot(A, rs, "Member") && A.NOP[rs] === "->") {
                    const y = hopChild(A, rhs, 0);
                    if (y !== 0) {
                        const ys = A.NM.get(y);
                        if (ys !== undefined && isLabSlot(A, ys, "Ident") && A.NNAME[ys] !== name) STEP.set(P[0] + "\0" + name, A.NNAME[ys]);
                    }
                }
                if (isLabSlot(A, rs, "Ident")) BACK.set(P[0] + "\0" + name + "\0" + A.NNAME[rs], P[1]);
            }
        }
        for (const [key, pre] of BACK) {
            const T = key.split("\0");
            if (STEP.get(T[0] + "\0" + T[2]) === T[1]) hopSite(A, SITES, Number(T[0]), pre);
        }
        emitSites(ctx, SITES);
    },

    "qQ54"(ctx) {
        const A = ctx.ast;
        const N = new Map();
        for (const [a, c] of A.CANDR) {
            const aslot = A.NM.get(a);
            if (aslot === undefined) continue;
            const fds = A.FD.get(A.NFID[aslot]);
            const x = A.FIRST.get(a);
            const xslot = A.NM.get(x);
            const cslot = A.NM.get(c);
            if (!fds || xslot === undefined || cslot === undefined) continue;
            if (!(A.NIDX[xslot] === 0 && isLabSlot(A, xslot, "Ident") && A.REFERS.has(x)) || A.NIDX[cslot] !== 1) continue;
            const args = A.ARGS.get(c);
            if (!args) continue;
            const rx = A.REFERS.get(x);
            for (let k = 0; k < args.length; k++) {
                const y = args[k];
                if (!(A.ARGI.get(y) === 0 && isLab(A, y, "Ident") && A.REFERS.has(y))) continue;
                const ry = A.REFERS.get(y);
                for (let dx = 0; dx < rx.length; dx++) {
                    for (let dy = 0; dy < ry.length; dy++) {
                        if (rx[dx] === ry[dy]) {
                            for (let f = 0; f < fds.length; f++) N.set(fds[f], (N.get(fds[f]) || 0) + 1);
                        }
                    }
                }
            }
        }
        for (const [f, cnt] of N) ctx.r2(qs(A.FDNAME.get(f)), cnt);
    },
};

export const QUERIES = {};
for (const k of Object.keys(CSV_QUERIES)) {
    const csvFn = CSV_QUERIES[k];
    const storeFn = STORE_QUERIES[k];
    QUERIES[k] = (ctx) => (ctx.useStore ? storeFn(ctx) : csvFn(ctx));
}
