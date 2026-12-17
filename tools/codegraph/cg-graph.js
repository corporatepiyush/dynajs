// Usage: ./dynajs tools/codegraph/cg-graph.js [-o OUT=./cg.out] [-m csv|run|queries] [--csv] [-j JOBS=4] [-t SECONDS=120] [--per-query] [--cflags STR] ROOT [ROOT...]
//        ./dynajs tools/codegraph/cg-graph.js --selftest [-o OUT]       env CG_CPARSE (parser, default tools/cparse.js). Exit 1 on a failure or a failed query, 2 on a usage error.
import * as file from "dyna:file";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";
import * as time from "dyna:time";
import { checkStoreManifest, hasStore, writeStoreManifest } from "./cg-store.js";
import { exportCsvFromStore } from "./cg-export-csv.js";

function writeStderr(s) {
    posix.write(2, s);
}

export function die(msg) {
    writeStderr("cg-graph: " + msg + "\n");
    sys.exit(1);
}

export function log_(msg) {
    const t = time.fromUnix(time.nowSec());
    const hh = String(t.hour).padStart(2, "0");
    const mm = String(t.min).padStart(2, "0");
    const ss = String(t.sec).padStart(2, "0");
    writeStderr(`${hh}:${mm}:${ss} ${msg}\n`);
}

function usage() {
    print(
        "usage: ./dynajs tools/codegraph/cg-graph.js [-o OUT] [-m MODE] [--csv] [-j JOBS] [-t SECONDS] [--per-query] [--cflags STR] ROOT [ROOT...]\n" +
        "       ./dynajs tools/codegraph/cg-graph.js --selftest [-o OUT]\n" +
        "  Parses every *.c/*.h under ROOT with cparse (macro-expanding, one preprocessor configuration) into a binary\n" +
        "  SyntaxTree + Graph code graph store (AST + symbols + calls) and queries it in DynaJS.\n" +
        "  -m csv      build store and export OUT/node_*.csv, OUT/rel_*.csv, OUT/cg.manifest (default)\n" +
        "  -m run      build binary store (zero CSVs unless --csv), then run every query of cg-queries.tsv -> OUT/results.tsv and OUT/q/ID.out\n" +
        "  -m queries  the queries only, on the binary store (OUT/store) or CSV files already in OUT\n" +
        "  --csv       with -m run, also export OUT/node_*.csv, OUT/rel_*.csv, and OUT/cg.manifest\n" +
        "  -o OUT      output directory (default ./cg.out); -j computing processes (default 4). The parse stage is always up to 8 chunks,\n" +
        "              at most -j at a time, so outputs do not depend on -j.\n" +
        "  --per-query one DynaJS process per query instead of one per query group (same results; for isolation and measurement)\n" +
        "  -t SECONDS  per-query limit (default 120): a watchdog kills a query process whose current query exceeds it; that query is rc 1, the rest resume\n" +
        "  --cflags    the compile flags of the tree; -D and -I are used. Code under an #if that is false in this configuration is not in the graph.\n" +
        "  File names containing a newline or a tab are rejected; non-UTF-8 files are parsed from a copy with high bytes as ?.\n" +
        "  --selftest builds hostile fixtures under OUT/selftest and checks the store, CSV export, and every query result."
    );
    sys.exit(2);
}

export function mkdirs(p) {
    file.makeDir(p, { recursive: true });
}

export function freshDir(d) {
    if (d === "" || d === "/" || d === "." || d === "..") die("refusing to replace '" + d + "'");
    if (file.exists(d)) {
        let ok = false;
        try { ok = file.stat(d + "/.cg-graph").isFile; } catch {}
        if (!ok) die("refusing to replace " + d + ": not created by cg-graph (pick another -o)");
        file.removeAll(d);
    }
    mkdirs(d);
    file.writeFile(d + "/.cg-graph", "");
}

export function tailErr(p, n) {
    if (!file.exists(p)) return;
    const text = file.readFile(p);
    if (!text) return;
    const lines = text.split("\n");
    if (lines.length > 0 && lines[lines.length - 1] === "") lines.pop();
    const start = Math.max(0, lines.length - n);
    for (let i = start; i < lines.length; i++) writeStderr(lines[i] + "\n");
}

function resolveBin(bin) {
    if (bin.includes("/")) {
        return bin.startsWith("/") ? bin : file.Path.cwd().resolve(bin).toString();
    }
    return sys.Which(bin) || bin;
}

function resolveHere() {
    let self = scriptArgs[0] || "";
    if (!self) die("run me as: ./dynajs path/to/cg-graph.js ...");
    const slash = self.lastIndexOf("/");
    let here = slash >= 0 ? self.slice(0, slash) : ".";
    if (!here.startsWith("/")) here = file.Path.cwd().resolve(here).toString();
    return here;
}

function isValidUtf8(bytes) {
    const n = bytes.length;
    for (let i = 0; i < n; i++) {
        const b = bytes[i];
        if (b < 0x80) continue;
        if (b >= 0xc2 && b <= 0xdf) {
            if (i + 1 >= n) return false;
            const b1 = bytes[++i];
            if ((b1 & 0xc0) !== 0x80) return false;
        } else if (b >= 0xe0 && b <= 0xef) {
            if (i + 2 >= n) return false;
            const b1 = bytes[++i], b2 = bytes[++i];
            if ((b1 & 0xc0) !== 0x80 || (b2 & 0xc0) !== 0x80) return false;
            if (b === 0xe0 && b1 < 0xa0) return false;
            if (b === 0xed && b1 > 0x9f) return false;
        } else if (b >= 0xf0 && b <= 0xf4) {
            if (i + 3 >= n) return false;
            const b1 = bytes[++i], b2 = bytes[++i], b3 = bytes[++i];
            if ((b1 & 0xc0) !== 0x80 || (b2 & 0xc0) !== 0x80 || (b3 & 0xc0) !== 0x80) return false;
            if (b === 0xf0 && b1 < 0x90) return false;
            if (b === 0xf4 && b1 > 0x8f) return false;
        } else {
            return false;
        }
    }
    return true;
}

const GEN_RE = /@generated|DO NOT EDIT|Code generated by|AUTO-GENERATED|autogenerated|This file was automatically generated/;
const HEAD_DECODER = new TextDecoder("utf-8", { fatal: false });
function inspectFile(W, k, p) {
    const bytes = file.readBytes(p);
    const n = bytes.length;
    // Check first 40 lines for generated marker
    let nlCount = 0, headEnd = n;
    for (let i = 0; i < n; i++) {
        if (bytes[i] === 10 && ++nlCount === 40) { headEnd = i; break; }
    }
    const gen = headEnd > 0 && GEN_RE.test(HEAD_DECODER.decode(bytes.subarray(0, headEnd)));
    let hasHigh = false;
    for (let i = 0; i < n; i++) {
        if (bytes[i] >= 0x80) { hasHigh = true; break; }
    }
    let bad = false;
    if (hasHigh && !isValidUtf8(bytes)) {
        const out = new Uint8Array(n);
        for (let i = 0; i < n; i++) out[i] = bytes[i] >= 0x80 ? 0x3f : bytes[i];
        file.writeFile(W + "/san/" + k + ".c", out);
        bad = true;
    }
    return { size: n, gen, bad };
}

function findFiles(roots) {
    const FOUND = new Map();
    for (let i = 0; i < roots.length; i++) {
        let r = roots[i];
        let isDir = false;
        try { isDir = file.stat(r).isDir; } catch {}
        if (!isDir) die("not a directory: " + r);
        if (r.startsWith("-")) r = "./" + r;
        if (r.length > 1 && r.endsWith("/")) r = r.slice(0, -1);
        const stack = [r];
        while (stack.length > 0) {
            const dir = stack.pop();
            const entries = file.readDir(dir);
            for (let j = 0; j < entries.length; j++) {
                const e = entries[j];
                const p = dir === "/" ? "/" + e.name : dir + "/" + e.name;
                const rel = p.slice(r.length);
                if (/[\n\t]/.test(rel)) die("file name with a newline or a tab under " + r);
                if (e.isDir && !e.isSymlink) {
                    stack.push(p);
                } else if (p.endsWith(".c") || p.endsWith(".h")) {
                    let isFile = e.isFile;
                    if (!isFile && e.isSymlink) {
                        try { isFile = file.stat(p).isFile; } catch {}
                    }
                    if (isFile) FOUND.set(p, rel.slice(1));
                }
            }
        }
    }
    return FOUND;
}

function configArgs(W, CFLAGS_, ROOTS) {
    const words = CFLAGS_ ? CFLAGS_.split(" ").filter(Boolean) : [];
    const defs = [];
    const incArgs = [];
    let src = "";
    for (let i = 0; i < words.length; i++) {
        const w = words[i];
        if (w.startsWith("-D") && w.length > 2) {
            defs.push(w);
            const body = w.slice(2);
            const eq = body.indexOf("=");
            src += "#define " + (eq >= 0 ? body.slice(0, eq) + " " + body.slice(eq + 1) : body + " 1") + "\n";
        } else if (w.startsWith("-I") && w.length > 2) {
            incArgs.push("-I", w.slice(2));
        }
    }
    const pre = W + "/predefine";
    const cc = sys.Which("cc");
    if (cc) {
        const res = sys.Exec(cc, ["-dM", "-E", "-x", "c", ...defs, "/dev/null"], { maxBuffer: 32 << 20 });
        if (res.code !== 0) die("cc -dM failed for the --cflags defines");
        file.writeFile(pre, res.stdout);
    } else {
        file.writeFile(pre, src);
    }
    for (let i = 0; i < ROOTS.length; i++) incArgs.push("-I", ROOTS[i]);
    return ["--predefine", pre, ...incArgs];
}

function checkManifest(OUT) {
    const f = OUT + "/cg.manifest";
    if (!file.exists(f)) die("no cg.manifest or store/manifest.bin in " + OUT + ": the build stage did not finish there; run -m run or -m csv");
    const lines = file.readFile(f).split("\n").filter(Boolean);
    if (lines.length === 0) die("cannot read " + f);
    for (let i = 0; i < lines.length; i++) {
        const P = lines[i].split("\t");
        const p = OUT + "/" + P[0];
        let st;
        try { st = file.stat(p); } catch { die("incomplete CSV set in " + OUT + ": " + P[0] + " is missing"); }
        if (st.size !== Number(P[1])) die("incomplete CSV set in " + OUT + ": " + P[0] + " has " + st.size + " bytes, the manifest says " + P[1]);
    }
}

async function stageBuild(cfg) {
    const { OUT, W, HERE, DYNAJS, JOBS, CFLAGS_, ROOTS, MODE, CSV } = cfg;
    freshDir(W);
    freshDir(OUT + "/store");
    for (const e of file.readDir(OUT)) {
        if ((e.name.startsWith("node_") || e.name.startsWith("rel_")) && e.name.endsWith(".csv")) {
            file.remove(OUT + "/" + e.name);
        }
    }
    mkdirs(W + "/san");
    if (file.exists(OUT + "/cg.manifest")) file.remove(OUT + "/cg.manifest");

    const FOUND = findFiles(ROOTS);
    const conf = configArgs(W, CFLAGS_, ROOTS);

    const defaultCparse = HERE + "/../cparse.js";
    const envCparse = sys.getEnv("CG_CPARSE") || "";
    const cparse = envCparse || defaultCparse;
    if (!file.exists(cparse)) die("parser not found: " + cparse);
    let useInproc = !envCparse;
    if (!useInproc) {
        try {
            useInproc = file.realPath(cparse).toString() === file.realPath(defaultCparse).toString();
        } catch {}
    }

    const sortedPaths = Array.from(FOUND.keys()).sort();
    const nf = sortedPaths.length;
    if (nf === 0) die("no .c/.h files under " + ROOTS.join(" "));

    const FPATH = [""], FREL = [""];
    const sz = [0], isbad = [false];
    let nbad = 0;
    let filesBuf = "";
    let genBuf = "";
    for (let i = 1; i <= nf; i++) {
        const p = sortedPaths[i - 1];
        const rel = FOUND.get(p);
        FPATH[i] = p;
        FREL[i] = rel;
        filesBuf += i + "\t" + p + "\t" + rel + "\n";
        const info = inspectFile(W, i, p);
        sz[i] = info.size + 2000;
        if (info.gen) genBuf += p + "\n";
        isbad[i] = info.bad;
        if (info.bad) nbad++;
    }
    file.writeFile(W + "/files", filesBuf);
    file.writeFile(W + "/gen", genBuf);

    // Greedy LPT into 8 chunks (deterministic regardless of JOBS)
    const nch = nf < 8 ? nf : 8;
    const load = new Float64Array(nch + 1);
    const CHUNK = Array.from({ length: nch + 1 }, () => []);
    const order = Array.from({ length: nf }, (_, idx) => idx + 1);
    order.sort((a, b) => (sz[b] - sz[a]) || (a - b));
    for (let oi = 0; oi < nf; oi++) {
        const i = order[oi];
        let best = 1;
        for (let k = 2; k <= nch; k++) if (load[k] < load[best]) best = k;
        load[best] += sz[i];
        CHUNK[best].push(i);
    }

    if (nbad) log_("non-UTF-8 files parsed from a sanitized copy (high bytes become ?): " + nbad);
    log_("files=" + nf + " processes=" + JOBS + " chunks=" + nch);

    const tParse = time.nowSec();
    const chunkJobs = [];
    for (let k = 1; k <= nch; k++) {
        const wd = W + "/c" + k;
        const sd = OUT + "/store/c" + k;
        mkdirs(sd);
        let listBuf = "", pathsBuf = "";
        for (let n = 0; n < CHUNK[k].length; n++) {
            const i = CHUNK[k][n];
            listBuf += i + "\t" + FPATH[i] + "\n";
            pathsBuf += (isbad[i] ? W + "/san/" + i + ".c" : FPATH[i]) + "\n";
        }
        const listFile = wd + ".list", pathsFile = wd + ".paths", factsFile = wd + ".facts";
        file.writeFile(listFile, listBuf);
        file.writeFile(pathsFile, pathsBuf);
        chunkJobs.push({ k, wd, sd, listFile, pathsFile, factsFile });
    }

    const chunkRc = new Int32Array(nch + 1);
    let nextJob = 0;
    async function runChunkWorker() {
        while (nextJob < chunkJobs.length) {
            const job = chunkJobs[nextJob++];
            const { k, wd, sd, listFile, pathsFile, factsFile } = job;
            if (useInproc) {
                const errFd = posix.open(wd + ".err", posix.O_WRONLY | posix.O_CREAT | posix.O_TRUNC, 0o644);
                let p;
                try {
                    p = new sys.Spawn(DYNAJS, [
                        HERE + "/cg-ast.js", "--inproc", "--paths", pathsFile, "--base", String(k * 100000000),
                        "--list", listFile, "--odir", sd, "--facts", factsFile, "--data", HERE + "/cg-data.tsv", ...conf,
                    ], {
                        stdin: "ignore", stdout: "ignore", stderr: errFd,
                    });
                } finally {
                    posix.close(errFd);
                }
                const r = await p.wait();
                chunkRc[k] = (r.code === 0 && !r.signal) ? 0 : 1;
            } else {
                let rfd = -1, wfd = -1, perrFd = -1, errFd = -1;
                let p1, p2;
                try {
                    [rfd, wfd] = posix.pipe();
                    perrFd = posix.open(wd + ".perr", posix.O_WRONLY | posix.O_CREAT | posix.O_TRUNC, 0o644);
                    errFd = posix.open(wd + ".err", posix.O_WRONLY | posix.O_CREAT | posix.O_TRUNC, 0o644);
                    p1 = new sys.Spawn(DYNAJS, [cparse, "--events", "--list", pathsFile, ...conf], {
                        stdin: "ignore", stdout: wfd, stderr: perrFd,
                    });
                    p2 = new sys.Spawn(DYNAJS, [
                        HERE + "/cg-ast.js", "--base", String(k * 100000000), "--list", listFile, "--odir", sd, "--facts", factsFile, "--data", HERE + "/cg-data.tsv",
                    ], {
                        stdin: rfd, stdout: "ignore", stderr: errFd,
                    });
                } finally {
                    if (rfd >= 0) posix.close(rfd);
                    if (wfd >= 0) posix.close(wfd);
                    if (perrFd >= 0) posix.close(perrFd);
                    if (errFd >= 0) posix.close(errFd);
                }
                const [r1, r2] = await Promise.all([p1.wait(), p2.wait()]);
                chunkRc[k] = (r1.code === 0 && !r1.signal && r2.code === 0 && !r2.signal) ? 0 : 1;
            }
        }
    }

    const parseSlots = Math.min(JOBS, nch);
    await Promise.all(Array.from({ length: parseSlots }, () => runChunkWorker()));

    let anyFail = false;
    for (let k = 1; k <= nch; k++) if (chunkRc[k] !== 0) anyFail = true;
    if (anyFail) {
        for (let k = 1; k <= nch; k++) { tailErr(W + "/c" + k + ".err", 20); tailErr(W + "/c" + k + ".perr", 5); }
        die("parse stage failed");
    }
    log_("parse+ast " + (time.nowSec() - tParse) + "s");

    const tLink = time.nowSec();
    const facts = [];
    for (let k = 1; k <= nch; k++) facts.push(W + "/c" + k + ".facts");

    const linkErrFd = posix.open(W + "/link.err", posix.O_WRONLY | posix.O_CREAT | posix.O_TRUNC, 0o644);
    let linkProc;
    try {
        linkProc = new sys.Spawn(DYNAJS, [
            HERE + "/cg-link.js", "--data", HERE + "/cg-data.tsv", "--files", W + "/files", "--gen", W + "/gen",
            "--store", OUT + "/store", "--chunks", String(nch), ...facts,
        ], { stdin: "ignore", stdout: "ignore", stderr: linkErrFd });
    } finally {
        posix.close(linkErrFd);
    }

    const linkRes = await linkProc.wait();
    if (linkRes.code !== 0 || linkRes.signal) {
        tailErr(W + "/link.err", 40);
        die("link stage failed");
    }
    const linkLog = file.readFile(W + "/link.err").trim();
    if (linkLog) log_(linkLog);
    log_("link " + (time.nowSec() - tLink) + "s");

    writeStoreManifest(OUT, nch);

    for (let k = 1; k <= nch; k++) {
        for (const suf of [".facts", ".list", ".paths"]) {
            const p = W + "/c" + k + suf;
            if (file.exists(p)) file.remove(p);
        }
    }
    file.removeAll(W + "/san");

    if (CSV || MODE === "csv") {
        const tExp = time.nowSec();
        const counts = exportCsvFromStore(OUT, HERE, nch);
        log_("export-csv " + (time.nowSec() - tExp) + "s (" + counts.size + " tables)");
        if (MODE === "csv" && !CSV) {
            file.removeAll(OUT + "/store");
        }
    }
}

function loadRegistry(HERE) {
    const QIDS = [];
    const QGRP = new Map();
    const UNSUPPORTED = [];
    const lines = file.readFile(HERE + "/cg-queries.tsv").split("\n").filter(Boolean);
    for (let i = 0; i < lines.length; i++) {
        const P = lines[i].split("\t");
        if (P[0] === "query") continue;
        QIDS.push(P[0]);
        QGRP.set(P[0], P[1]);
        if (!P[2]) UNSUPPORTED.push(P[0]);
    }
    return { QIDS, QGRP, UNSUPPORTED };
}

const AST_PTR_QUERIES = new Set(["pointer-chase"]);
const AST_DIV_QUERIES = new Set(["qQ54", "div-in-loop", "modulo-in-loop"]);
const AST_IO_QUERIES = new Set(["A11", "A12"]);

function planUnits(QIDS, QGRP, PER_QUERY) {
    const G = ["astPtr", "astDiv", "astIo", "ast", "hidden", "sym", "reach", "graph"];
    const GW = { astPtr: 55, astDiv: 50, astIo: 45, ast: 50, hidden: 35, sym: 22, reach: 5, graph: 10 };
    for (let i = 0; i < QIDS.length; i++) {
        const g = QGRP.get(QIDS[i]);
        if (!(g in GW)) die("query " + QIDS[i] + " has unknown group " + g);
    }
    const UIDS = [""];
    const UW = [0];
    for (let g = 0; g < G.length; g++) {
        const grp = G[g];
        let first = 0;
        for (let i = 0; i < QIDS.length; i++) {
            const qid = QIDS[i];
            let qg = QGRP.get(qid);
            if (!PER_QUERY && qg === "ast") {
                if (AST_PTR_QUERIES.has(qid)) qg = "astPtr";
                else if (AST_DIV_QUERIES.has(qid)) qg = "astDiv";
                else if (AST_IO_QUERIES.has(qid)) qg = "astIo";
            }
            if (qg !== grp) continue;
            if (PER_QUERY || !first) {
                UIDS.push(qid);
                UW.push(GW[grp]);
                first = UIDS.length - 1;
            } else {
                UIDS[first] += " " + qid;
            }
        }
    }
    return { UIDS, UW };
}

async function runUnits(cfg, UIDS, UW, a, b) {
    const { OUT, W, HERE, DYNAJS, JOBS, TIMEOUT, PER_QUERY } = cfg;
    const maxSlots = PER_QUERY ? JOBS : Math.min(JOBS, 6);
    const nslot = Math.min(maxSlots, b - a + 1);
    const load = new Int32Array(nslot);
    const slots = Array.from({ length: nslot }, () => []);
    for (let u = a; u <= b; u++) {
        let best = 0;
        for (let k = 1; k < nslot; k++) if (load[k] < load[best]) best = k;
        load[best] += UW[u];
        slots[best].push(u);
    }

    const active = new Set();
    const limitMs = TIMEOUT * 1000;
    const timer = setInterval(() => {
        const now = Date.now();
        for (const item of active) {
            if (item.killed) continue;
            try {
                const st = file.stat(item.statPath);
                if (now - st.mtimeMs > limitMs) {
                    item.killed = true;
                    file.writeFile(item.timeoutPath, TIMEOUT + "\n");
                    item.proc.kill("SIGKILL");
                }
            } catch {}
        }
    }, 100);

    async function runSlot(unitList) {
        for (let i = 0; i < unitList.length; i++) {
            const u = unitList[i];
            const base = W + "/q." + u;
            const errFd = posix.open(base + ".err", posix.O_WRONLY | posix.O_CREAT | posix.O_TRUNC, 0o644);
            let proc;
            try {
                proc = new sys.Spawn(DYNAJS, [HERE + "/cg-lib.js"], {
                    env: {
                        CG_IN: OUT,
                        CG_OUT: OUT + "/q",
                        CG_STAT: base + ".stat",
                        CG_QUERIES: HERE + "/cg-queries.tsv",
                        CG_IDS: UIDS[u],
                    },
                    extendEnv: true,
                    stdin: "ignore",
                    stdout: "ignore",
                    stderr: errFd,
                });
            } finally {
                posix.close(errFd);
            }
            const item = { u, proc, statPath: base + ".stat", timeoutPath: base + ".timeout", killed: false };
            active.add(item);
            const res = await proc.wait();
            active.delete(item);
            const rcStr = res.code !== null ? String(res.code) : "137";
            file.writeFile(base + ".rc", rcStr + "\n");
        }
    }

    try {
        await Promise.all(slots.map((s) => runSlot(s)));
    } finally {
        clearInterval(timer);
    }
    return nslot;
}

async function runQueries(cfg) {
    const { OUT, W, HERE, TIMEOUT, PER_QUERY } = cfg;
    const t0 = time.nowMillis();
    mkdirs(W);
    for (const e of file.readDir(W)) {
        if (/^q\..*\.(?:stat|err|rc|timeout)$/.test(e.name)) file.remove(W + "/" + e.name);
    }
    freshDir(OUT + "/q");
    const { QIDS, QGRP, UNSUPPORTED } = loadRegistry(HERE);
    const { UIDS, UW } = planUnits(QIDS, QGRP, PER_QUERY);

    const ROWS = new Map();
    const MS = new Map();
    const ERRF = new Map();
    let first = 1, last = UIDS.length - 1, nslot = 0, nfail = 0;

    while (first <= last) {
        const k = await runUnits(cfg, UIDS, UW, first, last);
        if (first === 1) nslot = k;
        let more = last;
        for (let u = first; u <= last; u++) {
            const base = W + "/q." + u;
            let loaded = false;
            if (file.exists(base + ".stat")) {
                const lines = file.readFile(base + ".stat").split("\n").filter(Boolean);
                for (let i = 0; i < lines.length; i++) {
                    const P = lines[i].split("\t");
                    if (P[0] === "@load") loaded = true;
                    else if (P[0] !== "@pid") { ROWS.set(P[0], Number(P[2])); MS.set(P[0], Number(P[3])); }
                }
            }
            const rc = file.exists(base + ".rc") ? file.readFile(base + ".rc").trim() : "";
            const P = UIDS[u].split(" ").filter(Boolean);
            let ci = -1;
            for (let i = 0; i < P.length; i++) if (!ROWS.has(P[i])) { ci = i; break; }
            if (rc === "0" && ci < 0) continue;
            nfail++;
            const timedOut = file.exists(base + ".timeout");
            log_("query process " + u + (timedOut ? " timed out after " + TIMEOUT + "s" : " failed") + " (rc " + (rc === "" ? "none" : rc) + (ci >= 0 ? ", at " + P[ci] : "") + "): " + UIDS[u]);
            tailErr(base + ".err", 10);
            if (ci < 0) {
                for (let i = 0; i < P.length; i++) { ERRF.set(P[i], base + ".err"); ROWS.delete(P[i]); }
            } else if (!loaded) {
                for (let i = ci; i < P.length; i++) ERRF.set(P[i], base + ".err");
            } else {
                ERRF.set(P[ci], base + ".err");
                const rest = P.slice(ci + 1).join(" ");
                if (rest !== "") { UIDS.push(rest); UW.push(UW[u]); more++; }
            }
        }
        first = last + 1;
        last = more;
    }

    const resPath = OUT + "/results.tsv";
    let resText = "query\trc\trows\tms\n";
    let nok = 0;
    for (let i = 0; i < QIDS.length; i++) {
        const u = QIDS[i];
        if (ROWS.has(u)) {
            resText += `${u}\t0\t${ROWS.get(u)}\t${MS.get(u)}\n`;
            nok++;
        } else {
            resText += `${u}\t1\t0\t0\n`;
            const ef = OUT + "/q/" + u + ".err";
            const src = ERRF.get(u);
            file.writeFile(ef, src && file.exists(src) ? file.readFile(src) : "");
        }
    }
    file.writeFile(resPath, resText);
    if (UNSUPPORTED.length > 0) {
        log_("unsupported, always 0 rows (need Layout/StructSize from a compiler): " + UNSUPPORTED.join(" "));
    }
    const elapsed = ((time.nowMillis() - t0) / 1000).toFixed(1);
    log_(`queries ${elapsed}s: ${nok} ok of ${QIDS.length}, ${last} processes in ${nslot} slots -> ${resPath}`);
    if (nok !== QIDS.length || nfail) die("queries failed");
}

function parseCliArgs(argv) {
    const defJobs = String(Math.min(8, Math.max(4, sys.cpuInfo().threads || 4)));
    let OUT = "./cg.out", MODE = "csv", JOBS = defJobs, SELFTEST = false, PER_QUERY = false, CSV = false, TIMEOUT = "120", CFLAGS_ = "";
    let i = 1;
    if (i < argv.length && argv[i] === "--selftest") { SELFTEST = true; i++; }
    for (; i < argv.length; i++) {
        const a = argv[i];
        if (a === "--") { i++; break; }
        if (a === "--selftest") { SELFTEST = true; continue; }
        if (a === "--per-query") { PER_QUERY = true; continue; }
        if (a === "--csv") { CSV = true; continue; }
        if (a === "--cflags") { if (i + 1 >= argv.length) usage(); CFLAGS_ = argv[++i]; continue; }
        if (!a.startsWith("-") || a.length < 2) break;
        const o = a[1];
        if (!"omjt".includes(o)) usage();
        let v;
        if (a.length > 2) v = a.slice(2);
        else { if (i + 1 >= argv.length) usage(); v = argv[++i]; }
        if (o === "o") OUT = v;
        else if (o === "m") MODE = v;
        else if (o === "t") TIMEOUT = v;
        else JOBS = v;
    }
    const ROOTS = argv.slice(i);
    if (!/^(?:csv|run|queries)$/.test(MODE)) usage();
    if (!/^[0-9]+$/.test(JOBS) || !/^[1-9][0-9]*$/.test(TIMEOUT)) usage();
    let jobsNum = Number(JOBS);
    if (jobsNum < 1) usage();
    const maxCpu = Math.max(4, sys.cpuInfo().threads || 4);
    if (jobsNum > maxCpu) jobsNum = maxCpu;
    return { OUT, MODE, JOBS: jobsNum, SELFTEST, PER_QUERY, CSV, TIMEOUT: Number(TIMEOUT), CFLAGS_, ROOTS };
}

async function main() {
    const HERE = resolveHere();
    const DYNAJS = resolveBin(sys.args()[0] || "./dynajs");
    const opts = parseCliArgs(scriptArgs);
    const t0 = time.nowSec();
    mkdirs(opts.OUT);
    const OUTABS = file.realPath(opts.OUT).toString();
    const W = opts.OUT + "/work";
    const cfg = { ...opts, HERE, DYNAJS, OUTABS, W };

    if (opts.SELFTEST) {
        const { cg_selftest } = await import("./cg-selftest.js");
        await cg_selftest({ ...cfg, freshDir, log_, mkdirs, tailErr });
        return;
    }
    if (opts.MODE !== "queries") {
        if (opts.ROOTS.length === 0) usage();
        await stageBuild(cfg);
    } else {
        if (hasStore(opts.OUT)) checkStoreManifest(opts.OUT, die);
        else checkManifest(opts.OUT);
    }
    if (opts.MODE !== "csv") {
        await runQueries(cfg);
    }
    log_("done " + (time.nowSec() - t0) + "s out=" + opts.OUT);
}

if (scriptArgs[0] && scriptArgs[0].endsWith("cg-graph.js")) {
    main().catch((err) => {
        writeStderr((err && err.stack ? err.stack : String(err)) + "\n");
        sys.exit(1);
    });
}
