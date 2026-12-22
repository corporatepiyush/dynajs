// Usage: ./dynajs tools/codegraph/cg-link.js --data DATA --files FILES --gen GEN --store DIR --chunks N FACTS...
// Internal linker worker run by tools/codegraph/cg-graph.js. Links per-chunk facts and merges symtabs into binary store tables and Graphs.
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { buildGraph, csrReachable, readBin, writeBin } from "./cg-store.js";

function dirof(p) {
    const i = p.lastIndexOf("/");
    return i >= 0 ? p.slice(0, i) : ".";
}
function normpath(p) {
    const lead = p.startsWith("/") ? "/" : "";
    const parts = p.split("/");
    const o = [];
    for (let i = 0; i < parts.length; i++) {
        const seg = parts[i];
        if (seg === "" || seg === ".") continue;
        if (seg === ".." && o.length > 0 && o[o.length - 1] !== "..") {
            o.pop();
            continue;
        }
        o.push(seg);
    }
    return lead + o.join("/");
}
function moduleof(rel) {
    const a = rel.split("/");
    if (a.length <= 1) return "(root)";
    let lim = /^(?:src|lib|source|internal|pkg|app)$/.test(a[0]) ? 3 : 2;
    if (lim > a.length - 1) lim = a.length - 1;
    return a.slice(0, lim).join("/");
}

const TESTSEG = new Set([
    "test", "tests", "test-d", "spec", "specs", "__tests__", "__snapshots__",
    "testing", "e2e", "integration-tests", "integration_tests", "testdata",
    "test_data", "test-data", "fixture", "fixtures",
]);
function istest(rel) {
    const a = rel.toLowerCase().split("/");
    for (let i = 0; i < a.length; i++) if (TESTSEG.has(a[i])) return 1;
    const slash = rel.lastIndexOf("/");
    const b = slash >= 0 ? rel.slice(slash + 1) : rel;
    return (/^(?:test_|t_)/.test(b) || /_test\.[ch]$/.test(b)) ? 1 : 0;
}

function parseArgs(argv) {
    let data = "", files = "", gen = "", store = "", nch = 0;
    const facts = [];
    for (let i = 1; i < argv.length; i++) {
        const a = argv[i];
        if (a === "--data") data = argv[++i];
        else if (a === "--files") files = argv[++i];
        else if (a === "--gen") gen = argv[++i];
        else if (a === "--store") store = argv[++i];
        else if (a === "--chunks") nch = Number(argv[++i]);
        else facts.push(a);
    }
    return { data, files, gen, store, nch, facts };
}

const { data: DATA, files: FILES, gen: GEN, store: STORE, nch: NCH, facts: FACTS } = parseArgs(scriptArgs);

const HZ = new Map();
const LIBC = new Set();
const BP = [];
{
    const lines = file.readFile(DATA).split("\n");
    for (let i = 0; i < lines.length; i++) {
        const line = lines[i];
        if (!line) continue;
        const arr = line.split("\t");
        if (arr[0] === "hz") HZ.set(arr[1], arr[2]);
        else if (arr[0] === "libc") LIBC.add(arr[1]);
        else if (arr[0] === "bpre") BP.push(arr[1]);
    }
}

let NFILE = 0, NMOD = 0;
const fpath = [];
const fileid = new Map();
const fext = [];
const ftest = [];
const fmod = [];
const froot = [];
const modid = new Map();
const modname = [""];

{
    const lines = file.readFile(FILES).split("\n");
    for (let i = 0; i < lines.length; i++) {
        const line = lines[i];
        if (!line) continue;
        const arr = line.split("\t");
        const no = Number(arr[0]);
        const path = arr[1];
        const rel = arr[2];
        fpath[no] = path;
        fileid.set(path, no);
        if (no > NFILE) NFILE = no;
        const dot = path.lastIndexOf(".");
        fext[no] = dot >= 0 ? path.slice(dot + 1) : path;
        ftest[no] = istest(rel);
        const mn = moduleof(rel);
        let mid = modid.get(mn);
        if (mid === undefined) {
            mid = ++NMOD;
            modid.set(mn, mid);
            modname[mid] = mn;
        }
        fmod[no] = mid;
        froot[no] = path.slice(0, path.length - rel.length);
    }
}

const GENF = new Set();
{
    const text = file.readFile(GEN);
    if (text) {
        const lines = text.split("\n");
        for (let i = 0; i < lines.length; i++) if (lines[i]) GENF.add(lines[i]);
    }
}

let NID = 2000000;
function nid() { return ++NID; }

const CATS = ["memory", "io", "stdio", "exec", "libm", "integer", "concurrency", "reentrancy"];

// Pass 1: collect function names
const isfn = new Set();
for (let fi = 0; fi < FACTS.length; fi++) {
    const r = new file.FileReader(FACTS[fi], { bufferSize: 262144 });
    let line;
    while ((line = r.readLine()) !== null) {
        if (line.charCodeAt(0) === 83 && line.charCodeAt(1) === 9) { // S\t
            const t1 = line.indexOf("\t", 2);
            const t2 = line.indexOf("\t", t1 + 1);
            isfn.add(line.slice(t1 + 1, t2));
        }
    }
    r.close();
}

// Pass 2: collect all facts
const flines = new Int32Array(NFILE + 1);
const fns = [];
const SL = new Map();
const sname = new Map();
const sfile = new Map();
const sstat = new Map();
const byname = new Map();

const cfile = [], cfid = [], cname = [], cline = [], cid = [], cdis = [];
const declared = new Set();
const declseen = new Set();
const declfiles = new Map();
const isglobal = new Set();
const ofile = [], okind = [], oname = [], oline = [];
const mcalls = new Map();
const incf = [], inct = [], increl = [], incline = [];
const af = [], afid = [], aname = [], aline = [], aamp = [];
const wfid = [], wname = [];

const tDecl = { id: [], FileID: [], Name: [], Line: [] };
const tGlobal = { id: [], FileID: [], Name: [], Line: [], IsStatic: [], IsExtern: [], IsConst: [], IsVolatile: [], IsAtomic: [], IsArray: [], PtrDepth: [], HasInit: [], ModuleID: [] };

for (let fi = 0; fi < FACTS.length; fi++) {
    const r = new file.FileReader(FACTS[fi], { bufferSize: 262144 });
    let line;
    while ((line = r.readLine()) !== null) {
        if (!line) continue;
        const c0 = line.charCodeAt(0);
        const f = line.split("\t");
        if (c0 === 70) { // F
            flines[Number(f[1])] = Number(f[2]);
        } else if (c0 === 83) { // S
            const id = f[1];
            fns.push(id);
            SL.set(id, f);
            sname.set(id, f[2]);
            sfile.set(id, Number(f[3]));
            sstat.set(id, Number(f[7]));
            let arr = byname.get(f[2]);
            if (!arr) { arr = []; byname.set(f[2], arr); }
            arr.push(id);
        } else if (c0 === 67) { // C
            cfile.push(Number(f[1]));
            cfid.push(f[2]);
            cname.push(f[3]);
            cline.push(f[4]);
            cid.push(f[5]);
            cdis.push(Number(f[6]));
        } else if (c0 === 80) { // P
            const nm = f[2];
            const fno = Number(f[1]);
            declared.add(nm);
            const dk = nm + "\0" + fno;
            if (!declseen.has(dk)) {
                declseen.add(dk);
                let arr = declfiles.get(nm);
                if (!arr) { arr = []; declfiles.set(nm, arr); }
                arr.push(fno);
            }
            const did = nid();
            tDecl.id.push(did);
            tDecl.FileID.push(fno);
            tDecl.Name.push(nm);
            tDecl.Line.push(Number(f[3]));
        } else if (c0 === 71) { // G
            const fno = Number(f[1]);
            isglobal.add(f[2]);
            const gid = nid();
            tGlobal.id.push(gid);
            tGlobal.FileID.push(fno);
            tGlobal.Name.push(f[2]);
            tGlobal.Line.push(Number(f[3]));
            tGlobal.IsStatic.push(Number(f[4]));
            tGlobal.IsExtern.push(Number(f[5]));
            tGlobal.IsConst.push(Number(f[6]));
            tGlobal.IsVolatile.push(Number(f[7]));
            tGlobal.IsAtomic.push(Number(f[8]));
            tGlobal.IsArray.push(Number(f[10]) > 0 ? 1 : 0);
            tGlobal.PtrDepth.push(Number(f[9]));
            tGlobal.HasInit.push(Number(f[11]));
            tGlobal.ModuleID.push(fmod[fno]);
        } else if (c0 === 84) { // T
            ofile.push(Number(f[1]));
            okind.push(f[2]);
            oname.push(f[3]);
            oline.push(f[4]);
        } else if (c0 === 77) { // M
            ofile.push(Number(f[1]));
            okind.push("macro");
            oname.push(f[2]);
            oline.push(f[3]);
            const mc = f[5] || "";
            if (mc !== "") {
                const prev = mcalls.get(f[2]);
                mcalls.set(f[2], prev ? prev + " " + mc : mc);
            } else if (!mcalls.has(f[2])) {
                mcalls.set(f[2], "");
            }
        } else if (c0 === 73) { // I
            incf.push(Number(f[1]));
            inct.push(f[2]);
            increl.push(Number(f[3]));
            incline.push(Number(f[4]));
        } else if (c0 === 65) { // A
            if (isfn.has(f[3])) {
                af.push(Number(f[1]));
                afid.push(f[2]);
                aname.push(f[3]);
                aline.push(Number(f[4]));
                aamp.push(Number(f[5]));
            }
        } else if (c0 === 87) { // W
            wfid.push(f[1]);
            wname.push(f[2]);
        }
    }
    r.close();
}

// Resolve includes and build dyna:mmapds Graph for include reachability
const bybase = new Map();
for (let i = 1; i <= NFILE; i++) {
    if (fpath[i] === undefined) continue;
    const slash = fpath[i].lastIndexOf("/");
    const base = slash >= 0 ? fpath[i].slice(slash + 1) : fpath[i];
    if (bybase.has(base)) bybase.set(base, 0);
    else bybase.set(base, i);
}

const tImport = { id: [], FileID: [], Target: [], Kind: [], Line: [], IsRelative: [], IsExternal: [], HasTargetID: [], TargetID: [] };
const tIncludes = { s: [], t: [], line: [] };
const incSrc = [];
const incDst = [];
const adjseen = new Set();

for (let i = 0; i < incf.length; i++) {
    const f = incf[i], t = inct[i];
    let tgt = 0;
    let cand = normpath(dirof(fpath[f]) + "/" + t);
    if (fileid.has(cand)) tgt = fileid.get(cand);
    else {
        cand = normpath(froot[f] + t);
        if (fileid.has(cand)) tgt = fileid.get(cand);
        else {
            const slash = t.lastIndexOf("/");
            const base = slash >= 0 ? t.slice(slash + 1) : t;
            const bi = bybase.get(base);
            if (bi) {
                const c2 = fpath[bi];
                if (c2 === t || (c2.length > t.length && c2.endsWith("/" + t))) tgt = bi;
            }
        }
    }
    const iid = nid();
    tImport.id.push(iid);
    tImport.FileID.push(f);
    tImport.Target.push(t);
    tImport.Kind.push("include");
    tImport.Line.push(incline[i]);
    tImport.IsRelative.push(increl[i]);
    tImport.IsExternal.push(tgt === 0 ? 1 : 0);
    tImport.HasTargetID.push(tgt !== 0 ? "true" : "false");
    tImport.TargetID.push(tgt !== 0 ? String(tgt) : "");
    if (tgt !== 0) {
        tIncludes.s.push(f);
        tIncludes.t.push(tgt);
        tIncludes.line.push(incline[i]);
        if (tgt !== f) {
            const ak = f * (NFILE + 1) + tgt;
            if (!adjseen.has(ak)) {
                adjseen.add(ak);
                incSrc.push(f);
                incDst.push(tgt);
            }
        }
    }
}

const incGraph = incSrc.length > 0
    ? buildGraph(new Int32Array(incSrc), new Int32Array(incDst), { directed: true, nodes: NFILE + 1 })
    : null;
const incCsr = incGraph ? incGraph.exportCSR() : null;
const reachCache = new Map();

function includes(from, to) {
    if (!incCsr) return false;
    let set = reachCache.get(from);
    if (set === undefined) {
        const nodes = csrReachable(incCsr, from);
        set = new Set();
        for (let i = 1; i < nodes.length; i++) set.add(nodes[i]);
        reachCache.set(from, set);
    }
    return set.has(to);
}

function pickbydecl(name, f, c) {
    const d = declfiles.get(name);
    if (!d) return "";
    let pick = "";
    for (let i = 0; i < d.length; i++) {
        const df = d[i];
        if (df !== f && !includes(f, df)) continue;
        for (let x = 0; x < c.length; x++) {
            const cx = c[x];
            if (sstat.get(cx) || (sfile.get(cx) !== df && !includes(sfile.get(cx), df))) continue;
            if (pick && pick !== cx) return "";
            pick = cx;
        }
    }
    return pick;
}

const PK = new Map();
function pick(name, f) {
    const key = name + "\0" + f;
    let res = PK.get(key);
    if (res !== undefined) return res;
    const c = byname.get(name);
    if (!c) { PK.set(key, ""); return ""; }
    for (let x = 0; x < c.length; x++) {
        if (sfile.get(c[x]) === f) { PK.set(key, c[x]); return c[x]; }
    }
    let ext = "", extn = 0, extmod = "", extmodn = 0, inc = "";
    const mid = fmod[f];
    for (let x = 0; x < c.length; x++) {
        const cx = c[x];
        if (sstat.get(cx)) {
            if (!inc && includes(f, sfile.get(cx))) inc = cx;
            continue;
        }
        if (extn === 0) ext = cx;
        extn++;
        if (fmod[sfile.get(cx)] === mid) {
            if (extmodn === 0) extmod = cx;
            extmodn++;
        }
    }
    if (inc) res = inc;
    else if (extn === 1) res = ext;
    else if (extmodn === 1) res = extmod;
    else if (extn > 1) res = pickbydecl(name, f, c);
    else res = "";
    PK.set(key, res);
    return res;
}

function isext(name) {
    if (LIBC.has(name)) return true;
    for (let i = 0; i < BP.length; i++) if (name.startsWith(BP[i])) return true;
    return /^(?:v|_mm|sv)[a-z0-9]*_[a-z0-9_]+$/.test(name);
}
function allocmatch(n) {
    const lo = n.toLowerCase();
    return (lo.length > 5 && lo.endsWith("alloc")) || (lo.length > 4 && lo.endsWith("free")) || (lo.length > 6 && (lo.endsWith("strdup") || lo.endsWith("memdup")));
}

const hzkeys = [];
const hzp = new Map();
const hzc = new Map();
const hzn = new Map();
function hz(caller, name, cat, pri) {
    const k = caller + "\0" + name;
    const prev = hzn.get(k);
    if (prev === undefined) {
        hzkeys.push(k);
        hzp.set(k, pri);
        hzc.set(k, cat);
        hzn.set(k, 1);
    } else {
        if (pri < hzp.get(k)) { hzp.set(k, pri); hzc.set(k, cat); }
        hzn.set(k, prev + 1);
    }
}

const pairs = [];
const en = new Map();
const ens = new Map();
const eseen = new Set();
function edge(a, t, line) {
    const k = a + "\0" + t;
    const prev = en.get(k);
    if (prev === undefined) {
        pairs.push(k);
        en.set(k, 1);
        ens.set(k, 1);
        eseen.add(k + "\0" + line);
    } else {
        en.set(k, prev + 1);
        const lk = k + "\0" + line;
        if (!eseen.has(lk)) {
            eseen.add(lk);
            ens.set(k, ens.get(k) + 1);
        }
    }
}

function expand(caller, f, mname, line, depth) {
    const body = mcalls.get(mname);
    if (!body) return;
    const a = body.split(" ");
    for (let i = 0; i < a.length; i++) {
        const w = a[i];
        const t = pick(w, f);
        if (t) {
            edge(caller, t, line);
            if (allocmatch(w)) hz(caller, w, "alloc", 3);
        } else if (mcalls.has(w) && depth < 4 && w !== mname) {
            expand(caller, f, w, line, depth + 1);
        }
        const hcat = HZ.get(w);
        if (hcat !== undefined) hz(caller, w, hcat, 1);
    }
}

const nmacro = new Map();
const nunres = new Map();
const nextc = new Map();
function incMap(mp, k) { mp.set(k, (mp.get(k) || 0) + 1); }

const tTarget = { astId: [], symId: [] };
const NC = cfile.length;
for (let i = 0; i < NC; i++) {
    const callerStr = cfid[i];
    const hasCaller = callerStr !== "0" && callerStr !== "";
    const f = cfile[i];
    const name = cname[i];
    const t = pick(name, f);
    if (t) {
        tTarget.astId.push(Number(cid[i]));
        tTarget.symId.push(Number(t));
        if (hasCaller) {
            edge(callerStr, t, cline[i]);
            if (allocmatch(name)) hz(callerStr, name, "alloc", 3);
            if (cdis[i]) hz(callerStr, name, "discard", 2);
        }
    } else if (hasCaller) {
        if (mcalls.has(name)) {
            incMap(nmacro, callerStr);
            expand(callerStr, f, name, cline[i], 1);
        } else if (byname.has(name)) {
            incMap(nunres, callerStr);
        } else if (isext(name) || declared.has(name)) {
            incMap(nextc, callerStr);
        } else {
            incMap(nunres, callerStr);
        }
    }
    if (hasCaller) {
        const hcat = HZ.get(name);
        if (hcat !== undefined) hz(callerStr, name, hcat, 1);
    }
}

const rec = new Map();
const fanout = new Map();
const fanin = new Map();
const tCalls = { s: [], t: [], n: [], ns: [], sameFile: [], sameModule: [] };
for (let i = 0; i < pairs.length; i++) {
    const k = pairs[i];
    const sep = k.indexOf("\0");
    const a = k.slice(0, sep);
    const b = k.slice(sep + 1);
    if (a === b) rec.set(a, 1);
    else { incMap(fanout, a); incMap(fanin, b); }
    const sa = sfile.get(a), sb = sfile.get(b);
    tCalls.s.push(Number(a));
    tCalls.t.push(Number(b));
    tCalls.n.push(en.get(k));
    tCalls.ns.push(ens.get(k));
    tCalls.sameFile.push(sa === sb ? 1 : 0);
    tCalls.sameModule.push(fmod[sa] === fmod[sb] ? 1 : 0);
}

const nfree = new Map();
const nalloc = new Map();
const catn = new Map();
const tHazard = { id: [], SymbolID: [], Pattern: [], Category: [], N: [] };
for (let i = 0; i < hzkeys.length; i++) {
    const k = hzkeys[i];
    const sep = k.indexOf("\0");
    const a = k.slice(0, sep);
    const pat = k.slice(sep + 1);
    const cat = hzc.get(k);
    const cnt = hzn.get(k);
    const hid = nid();
    tHazard.id.push(hid);
    tHazard.SymbolID.push(Number(a));
    tHazard.Pattern.push(pat);
    tHazard.Category.push(cat);
    tHazard.N.push(cnt);
    if (cat === "alloc") {
        if (pat === "free" || pat.toLowerCase().endsWith("free")) nfree.set(a, (nfree.get(a) || 0) + cnt);
        else nalloc.set(a, (nalloc.get(a) || 0) + cnt);
    } else {
        const ck = a + "\0" + cat;
        catn.set(ck, (catn.get(ck) || 0) + cnt);
    }
}

const gw = new Map();
for (let i = 0; i < wfid.length; i++) {
    if (isglobal.has(wname[i])) incMap(gw, wfid[i]);
}

const tAddrTaken = { id: [], Name: [], Line: [], Kind: [], SymbolID: [], HasSym: [], FileID: [] };
const NA = af.length;
for (let i = 0; i < NA; i++) {
    const hs = Number(afid[i]) > 0;
    const aid = nid();
    tAddrTaken.id.push(aid);
    tAddrTaken.Name.push(aname[i]);
    tAddrTaken.Line.push(aline[i]);
    tAddrTaken.Kind.push((hs ? "fn" : "") + (aamp[i] ? "addr" : "ref"));
    tAddrTaken.SymbolID.push(hs ? afid[i] : "");
    tAddrTaken.HasSym.push(hs ? "true" : "false");
    tAddrTaken.FileID.push(af[i]);
}

const nsym = new Int32Array(NMOD + 1);
const nfiles = new Int32Array(NMOD + 1);
for (let i = 0; i < fns.length; i++) nsym[fmod[sfile.get(fns[i])]]++;
for (let i = 1; i <= NFILE; i++) if (fpath[i] !== undefined) nfiles[fmod[i]]++;

const tModule = { id: [], cgid: [], name: [], nFiles: [], nSymbols: [] };
for (let k = 1; k <= NMOD; k++) {
    tModule.id.push(1000000 + k);
    tModule.cgid.push(k);
    tModule.name.push(modname[k]);
    tModule.nFiles.push(nfiles[k]);
    tModule.nSymbols.push(nsym[k]);
}

const tFile = { id: [], path: [], module: [], lang: [], ext: [], lines: [], isTest: [], isGenerated: [], modNodeId: [] };
for (let i = 1; i <= NFILE; i++) {
    if (fpath[i] === undefined) continue;
    tFile.id.push(i);
    tFile.path.push(fpath[i]);
    tFile.module.push(modname[fmod[i]]);
    tFile.lang.push("c");
    tFile.ext.push(fext[i]);
    tFile.lines.push(flines[i]);
    tFile.isTest.push(ftest[i] ? "true" : "false");
    tFile.isGenerated.push(GENF.has(fpath[i]) ? "true" : "false");
    tFile.modNodeId.push(1000000 + fmod[i]);
}

const tSymbol = {
    id: [], ID: [], Name: [], Kind: [], FileID: [], ModuleID: [], LineStart: [], LineEnd: [],
    Sloc: [], IsStatic: [], IsInline: [], IsPublic: [], IsTest: [], IsEntrypoint: [], IsGenerated: [],
    IsVariadic: [], NParams: [], Cyclomatic: [], NBranches: [], NLoops: [], NSwitch: [], NGotos: [],
    NLabels: [], NReturns: [], RetNull: [], RetNeg: [], RetZero: [], NErrno: [], NCalls: [], NFnptrCalls: [],
    NRestrict: [], NVariadicFmt: [], NEpoll: [], NUring: [], NKqueue: [], NLockAcquire: [], NLockRelease: [],
    NMemcpy: [], NLocals: [], ReturnType: [], Signature: [], FanIn: [], FanOut: [], IsRecursive: [],
    NUnresolvedCalls: [], NExternalCalls: [], NMacroCalls: [], NGlobalWrite: [],
    NMemory: [], NIO: [], NStdio: [], NExec: [], NLibm: [], NInteger: [], NConcurrency: [], NReentrancy: [],
    NAlloc: [], NFree: [], path: [], module: [],
};

const symIdToIdx = new Map();
for (let i = 0; i < fns.length; i++) {
    const s = fns[i];
    const sn = Number(s);
    symIdToIdx.set(sn, tSymbol.id.length);
    const v = SL.get(s);
    const f = Number(v[3]);
    const isStat = Number(v[7]);
    const isEntry = (v[2] === "main" || v[2] === "LLVMFuzzerTestOneInput") ? 1 : 0;
    const isGen = GENF.has(fpath[f]) ? 1 : 0;
    tSymbol.id.push(sn);
    tSymbol.ID.push(sn);
    tSymbol.Name.push(v[2]);
    tSymbol.Kind.push("function");
    tSymbol.FileID.push(f);
    tSymbol.ModuleID.push(fmod[f]);
    tSymbol.LineStart.push(Number(v[4]));
    tSymbol.LineEnd.push(Number(v[5]));
    tSymbol.Sloc.push(Number(v[6]));
    tSymbol.IsStatic.push(isStat);
    tSymbol.IsInline.push(Number(v[8]));
    tSymbol.IsPublic.push(isStat ? 0 : 1);
    tSymbol.IsTest.push(ftest[f]);
    tSymbol.IsEntrypoint.push(isEntry);
    tSymbol.IsGenerated.push(isGen);
    tSymbol.IsVariadic.push(Number(v[9]));
    tSymbol.NParams.push(Number(v[10]));
    tSymbol.Cyclomatic.push(Number(v[11]));
    tSymbol.NBranches.push(Number(v[12]));
    tSymbol.NLoops.push(Number(v[13]));
    tSymbol.NSwitch.push(Number(v[14]));
    tSymbol.NGotos.push(Number(v[15]));
    tSymbol.NLabels.push(Number(v[16]));
    tSymbol.NReturns.push(Number(v[17]));
    tSymbol.RetNull.push(Number(v[18]));
    tSymbol.RetNeg.push(Number(v[19]));
    tSymbol.RetZero.push(Number(v[20]));
    tSymbol.NErrno.push(Number(v[21]));
    tSymbol.NCalls.push(Number(v[22]));
    tSymbol.NFnptrCalls.push(Number(v[23]));
    tSymbol.NRestrict.push(Number(v[24]));
    tSymbol.NVariadicFmt.push(Number(v[25]));
    tSymbol.NEpoll.push(Number(v[26]));
    tSymbol.NUring.push(Number(v[27]));
    tSymbol.NKqueue.push(Number(v[28]));
    tSymbol.NLockAcquire.push(Number(v[29]));
    tSymbol.NLockRelease.push(Number(v[30]));
    tSymbol.NMemcpy.push(Number(v[31]));
    tSymbol.NLocals.push(Number(v[32]));
    tSymbol.ReturnType.push(v[33] || "");
    tSymbol.Signature.push(v[34] || "");
    tSymbol.FanIn.push(fanin.get(s) || 0);
    tSymbol.FanOut.push(fanout.get(s) || 0);
    tSymbol.IsRecursive.push(rec.get(s) || 0);
    tSymbol.NUnresolvedCalls.push(nunres.get(s) || 0);
    tSymbol.NExternalCalls.push(nextc.get(s) || 0);
    tSymbol.NMacroCalls.push(nmacro.get(s) || 0);
    tSymbol.NGlobalWrite.push(gw.get(s) || 0);
    tSymbol.NMemory.push(catn.get(s + "\0" + CATS[0]) || 0);
    tSymbol.NIO.push(catn.get(s + "\0" + CATS[1]) || 0);
    tSymbol.NStdio.push(catn.get(s + "\0" + CATS[2]) || 0);
    tSymbol.NExec.push(catn.get(s + "\0" + CATS[3]) || 0);
    tSymbol.NLibm.push(catn.get(s + "\0" + CATS[4]) || 0);
    tSymbol.NInteger.push(catn.get(s + "\0" + CATS[5]) || 0);
    tSymbol.NConcurrency.push(catn.get(s + "\0" + CATS[6]) || 0);
    tSymbol.NReentrancy.push(catn.get(s + "\0" + CATS[7]) || 0);
    tSymbol.NAlloc.push(nalloc.get(s) || 0);
    tSymbol.NFree.push(nfree.get(s) || 0);
    tSymbol.path.push(fpath[f]);
    tSymbol.module.push(modname[fmod[f]]);
}

for (let i = 0; i < ofile.length; i++) {
    const s = nid();
    const f = ofile[i];
    const ln = Number(oline[i]);
    const isGen = GENF.has(fpath[f]) ? 1 : 0;
    tSymbol.id.push(s);
    tSymbol.ID.push(s);
    tSymbol.Name.push(oname[i]);
    tSymbol.Kind.push(okind[i]);
    tSymbol.FileID.push(f);
    tSymbol.ModuleID.push(fmod[f]);
    tSymbol.LineStart.push(ln);
    tSymbol.LineEnd.push(ln);
    tSymbol.Sloc.push(0);
    tSymbol.IsStatic.push(0);
    tSymbol.IsInline.push(0);
    tSymbol.IsPublic.push(1);
    tSymbol.IsTest.push(ftest[f]);
    tSymbol.IsEntrypoint.push(0);
    tSymbol.IsGenerated.push(isGen);
    tSymbol.IsVariadic.push(0);
    tSymbol.NParams.push(0);
    tSymbol.Cyclomatic.push(0);
    tSymbol.NBranches.push(0);
    tSymbol.NLoops.push(0);
    tSymbol.NSwitch.push(0);
    tSymbol.NGotos.push(0);
    tSymbol.NLabels.push(0);
    tSymbol.NReturns.push(0);
    tSymbol.RetNull.push(0);
    tSymbol.RetNeg.push(0);
    tSymbol.RetZero.push(0);
    tSymbol.NErrno.push(0);
    tSymbol.NCalls.push(0);
    tSymbol.NFnptrCalls.push(0);
    tSymbol.NRestrict.push(0);
    tSymbol.NVariadicFmt.push(0);
    tSymbol.NEpoll.push(0);
    tSymbol.NUring.push(0);
    tSymbol.NKqueue.push(0);
    tSymbol.NLockAcquire.push(0);
    tSymbol.NLockRelease.push(0);
    tSymbol.NMemcpy.push(0);
    tSymbol.NLocals.push(0);
    tSymbol.ReturnType.push("");
    tSymbol.Signature.push("");
    tSymbol.FanIn.push(0);
    tSymbol.FanOut.push(0);
    tSymbol.IsRecursive.push(0);
    tSymbol.NUnresolvedCalls.push(0);
    tSymbol.NExternalCalls.push(0);
    tSymbol.NMacroCalls.push(0);
    tSymbol.NGlobalWrite.push(0);
    tSymbol.NMemory.push(0);
    tSymbol.NIO.push(0);
    tSymbol.NStdio.push(0);
    tSymbol.NExec.push(0);
    tSymbol.NLibm.push(0);
    tSymbol.NInteger.push(0);
    tSymbol.NConcurrency.push(0);
    tSymbol.NReentrancy.push(0);
    tSymbol.NAlloc.push(0);
    tSymbol.NFree.push(0);
    tSymbol.path.push(fpath[f]);
    tSymbol.module.push(modname[fmod[f]]);
}

// Merge per-chunk symtabs into unified store tables
const tLocal = { id: [], SymbolID: [], Line: [], Name: [], IsConst: [], HasInit: [], Ordinal: [] };
const tParam = { id: [], SymbolID: [], Pos: [], Name: [], HasName: [], Type: [], IsVariadic: [], IsRef: [] };
const tMemop = { id: [], SymbolID: [], FileID: [], Fn: [], Dst: [], Src: [], SizeArg: [], SizeBuf: [], DstTail: [], Line: [] };
const tAlloc = { id: [], SymbolID: [], FileID: [], Fn: [], SizeExpr: [], Line: [] };
const tLock = { id: [], SymbolID: [], FileID: [], Name: [], Line: [] };
const tApiUse = { id: [], SymbolID: [], FileID: [], NS: [], Fn: [], Line: [] };
const tSecret = { id: [], SymbolID: [], HasSym: [], FileID: [], Value: [], Line: [] };
const tCfg = { id: [], FileID: [], Directive: [], Expr: [], Line: [], IsConfig: [] };
const tBody = { s: [], t: [] };

function appendArr(dst, src) {
    for (let i = 0; i < src.length; i++) dst.push(src[i]);
}

for (let k = 1; k <= NCH; k++) {
    const p = STORE + "/c" + k + "/symtabs.bin";
    if (!file.exists(p)) continue;
    const st = readBin(p);
    if (st.Local && st.Local.id.length > 0) {
        appendArr(tLocal.id, st.Local.id);
        appendArr(tLocal.SymbolID, st.Local.symId);
        appendArr(tLocal.Line, st.Local.line);
        appendArr(tLocal.Name, st.Local.name);
        appendArr(tLocal.IsConst, st.Local.isConst);
        appendArr(tLocal.HasInit, st.Local.hasInit);
        appendArr(tLocal.Ordinal, st.Local.ordinal);
    }
    if (st.Param && st.Param.id.length > 0) {
        appendArr(tParam.id, st.Param.id);
        appendArr(tParam.SymbolID, st.Param.symId);
        appendArr(tParam.Pos, st.Param.pos);
        appendArr(tParam.Name, st.Param.name);
        for (let i = 0; i < st.Param.hasName.length; i++) tParam.HasName.push(st.Param.hasName[i] ? "true" : "false");
        appendArr(tParam.Type, st.Param.type);
        appendArr(tParam.IsVariadic, st.Param.isVariadic);
        appendArr(tParam.IsRef, st.Param.isRef);
    }
    if (st.Memop && st.Memop.id.length > 0) {
        appendArr(tMemop.id, st.Memop.id);
        appendArr(tMemop.SymbolID, st.Memop.symId);
        appendArr(tMemop.FileID, st.Memop.fileId);
        appendArr(tMemop.Fn, st.Memop.fn);
        appendArr(tMemop.Dst, st.Memop.dst);
        appendArr(tMemop.Src, st.Memop.src);
        appendArr(tMemop.SizeArg, st.Memop.sizeArg);
        appendArr(tMemop.SizeBuf, st.Memop.sizeBuf);
        appendArr(tMemop.DstTail, st.Memop.dstTail);
        appendArr(tMemop.Line, st.Memop.line);
    }
    if (st.Alloc && st.Alloc.id.length > 0) {
        appendArr(tAlloc.id, st.Alloc.id);
        appendArr(tAlloc.SymbolID, st.Alloc.symId);
        appendArr(tAlloc.FileID, st.Alloc.fileId);
        appendArr(tAlloc.Fn, st.Alloc.fn);
        appendArr(tAlloc.SizeExpr, st.Alloc.sizeExpr);
        appendArr(tAlloc.Line, st.Alloc.line);
    }
    if (st.Lock && st.Lock.id.length > 0) {
        appendArr(tLock.id, st.Lock.id);
        appendArr(tLock.SymbolID, st.Lock.symId);
        appendArr(tLock.FileID, st.Lock.fileId);
        appendArr(tLock.Name, st.Lock.name);
        appendArr(tLock.Line, st.Lock.line);
    }
    if (st.ApiUse && st.ApiUse.id.length > 0) {
        appendArr(tApiUse.id, st.ApiUse.id);
        appendArr(tApiUse.SymbolID, st.ApiUse.symId);
        appendArr(tApiUse.FileID, st.ApiUse.fileId);
        appendArr(tApiUse.NS, st.ApiUse.ns);
        appendArr(tApiUse.Fn, st.ApiUse.fn);
        appendArr(tApiUse.Line, st.ApiUse.line);
    }
    if (st.Secret && st.Secret.id.length > 0) {
        appendArr(tSecret.id, st.Secret.id);
        appendArr(tSecret.SymbolID, st.Secret.symId);
        for (let i = 0; i < st.Secret.id.length; i++) tSecret.HasSym.push("true");
        appendArr(tSecret.FileID, st.Secret.fileId);
        appendArr(tSecret.Value, st.Secret.val);
        appendArr(tSecret.Line, st.Secret.line);
    }
    if (st.Cfg && st.Cfg.id.length > 0) {
        appendArr(tCfg.id, st.Cfg.id);
        appendArr(tCfg.FileID, st.Cfg.fileId);
        appendArr(tCfg.Directive, st.Cfg.directive);
        appendArr(tCfg.Expr, st.Cfg.expr);
        appendArr(tCfg.Line, st.Cfg.line);
        appendArr(tCfg.IsConfig, st.Cfg.isConfig);
    }
    if (st.Body && st.Body.sym.length > 0) {
        appendArr(tBody.s, st.Body.sym);
        appendArr(tBody.t, st.Body.ast);
    }
    file.remove(p);
}

// Save all store tables
writeBin(STORE + "/t_Module.bin", tModule);
writeBin(STORE + "/t_File.bin", tFile);
writeBin(STORE + "/t_Symbol.bin", tSymbol);
writeBin(STORE + "/t_Global.bin", tGlobal);
writeBin(STORE + "/t_Decl.bin", tDecl);
writeBin(STORE + "/t_Import.bin", tImport);
writeBin(STORE + "/t_Hazard.bin", tHazard);
writeBin(STORE + "/t_AddrTaken.bin", tAddrTaken);
writeBin(STORE + "/t_Calls.bin", tCalls);
writeBin(STORE + "/t_Includes.bin", tIncludes);
writeBin(STORE + "/t_Target.bin", tTarget);
writeBin(STORE + "/t_Local.bin", tLocal);
writeBin(STORE + "/t_Param.bin", tParam);
writeBin(STORE + "/t_Memop.bin", tMemop);
writeBin(STORE + "/t_Alloc.bin", tAlloc);
writeBin(STORE + "/t_Lock.bin", tLock);
writeBin(STORE + "/t_ApiUse.bin", tApiUse);
writeBin(STORE + "/t_Secret.bin", tSecret);
writeBin(STORE + "/t_Cfg.bin", tCfg);
writeBin(STORE + "/t_Body.bin", tBody);

// Pre-build native Graphs for CALLS (dense symbol index) and INCLUDES (dense file index)
if (tCalls.s.length > 0) {
    const cs = new Int32Array(tCalls.s.length);
    const ct = new Int32Array(tCalls.t.length);
    for (let i = 0; i < tCalls.s.length; i++) {
        cs[i] = symIdToIdx.get(tCalls.s[i]);
        ct[i] = symIdToIdx.get(tCalls.t[i]);
    }
    const callGraph = buildGraph(cs, ct, { directed: true, nodes: tSymbol.id.length, path: new file.Path(STORE + "/calls.gr") });
    await callGraph.persist();
    callGraph.close();
}
if (tIncludes.s.length > 0) {
    const fileIdToIdx = new Map();
    for (let i = 0; i < tFile.id.length; i++) fileIdToIdx.set(tFile.id[i], i);
    const is = new Int32Array(tIncludes.s.length);
    const it = new Int32Array(tIncludes.t.length);
    for (let i = 0; i < tIncludes.s.length; i++) {
        is[i] = fileIdToIdx.get(tIncludes.s[i]);
        it[i] = fileIdToIdx.get(tIncludes.t[i]);
    }
    const fullIncGraph = buildGraph(is, it, { directed: true, nodes: tFile.id.length, path: new file.Path(STORE + "/inc.gr") });
    await fullIncGraph.persist();
    fullIncGraph.close();
}

const summary = `link: files=${NFILE} modules=${NMOD} functions=${fns.length} calls=${NC} pairs=${pairs.length} hazards=${hzkeys.length} addr=${NA}\n`;
const errW = sys.stderr().getWriter();
await errW.write(summary);
await errW.close();
