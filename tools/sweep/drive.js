// library: imported by tools/sweep.js
// Driver: CLI parsing, metadata loading, parallel Spawn shards, reporting, and selftest.
import * as file from "dyna:file";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";
import { MultiMatcher } from "dyna:matcher";
import {
    trim,
    u16len,
    u16head,
    normSnip,
    mask,
    parenEnd,
    closeParen,
    braceEnd,
    splitFns,
} from "./lib.js";
import { GL, RULE_FNS, PREFILTER_KEYS, prefilter, fctx, fileSet, clearFindings } from "./rules.js";
import { jctx, joinReset, slurpSafe, usedName, r18Col, r18Mask, e03ScanFile, metrics, runJoins } from "./joins.js";
import { issuesAfterQueue, statusReport, sweepJson, newestList, writeSamples } from "./report.js";
import { analyzeWorker, patchGuard, selftestPatch } from "./patch.js";

const JOINS_MAIN = ["D01", "E01", "E03", "E07", "F07b", "H01", "H02", "F09", "F26"];
const JOINS_MAIN_EARLY = ["E01", "E07", "F07b", "H01", "H02", "F09", "F26"];
const JOINS_MAIN_LATE = ["D01", "E03"];
const JOINS_C = ["B01", "B02", "A24", "C09", "C10", "C01"];
const JOINS_ALL = ["B01", "B02", "C01", "D01", "E01", "E03", "E07", "F07b", "H01", "H02", "F09", "A24", "C09", "F26", "C10"];

let shardTmp = "";
let timingEnabled = false;
const rtime = new Map();
const rules = [];
const ruleById = new Map();
const onlySet = new Set();
let hasOnly = false;
let activeRules = [];
let globList = [];
let globIdMap = new Map();
let classCache = new Map();
let results = [];
let seqCounter = 0;

function writeErr(msg) {
    posix.write(2, msg + "\n");
}

function die(msg) {
    writeErr(`sweep: ${msg}`);
    if (shardTmp) {
        try { file.removeAll(shardTmp); } catch {}
    }
    sys.exit(2);
}

function usage() {
    return (
        "usage: ./dynajs tools/sweep.js [--selftest] [--only CAT,...|RULE,...] --files a,b|@list [--out DIR] [--root DIR] [--samples N] [--update-baseline] [--patch FILE [--since YYYY-MM-DD]]\n" +
        "  repo-wide rule sweep: every rule, join and the --patch merge guard (R6 R7 R8).\n" +
        "  SWEEP_JOBS=N: N child dynajs worker processes (default scales to CPU threads, up to 8): >=3 = (N-1) line + 1 join; 1 or 2 = line only, joins in the driver; 0 = one process. --patch ignores it (always 2 analyze + 2 line processes)."
    );
}

function selfDir() {
    const argv0 = scriptArgs[0] || "tools/sweep.js";
    const slash = argv0.lastIndexOf("/");
    let dir = slash >= 0 ? argv0.slice(0, slash) : ".";
    if (!dir.startsWith("/")) dir = `${sys.cwd()}/${dir}`;
    return dir;
}

function selfScript() {
    const argv0 = scriptArgs[0] || "tools/sweep.js";
    return argv0.startsWith("/") ? argv0 : `${sys.cwd()}/${argv0}`;
}

function dynaBin() {
    return sys.args()[0] || "./dynajs";
}

function spawnSelf(extraArgs) {
    return new sys.Spawn(dynaBin(), [selfScript(), ...extraArgs], {
        stdin: "ignore",
        stdout: "ignore",
        stderr: "inherit",
    });
}

function loadMeta(dir) {
    const f = `${dir}/sweep/meta.dat`;
    const r = slurpSafe(f);
    if (!r.ok || !r.text) die(`cannot read ${f}`);
    rules.length = 0;
    ruleById.clear();
    const lines = r.text.split("\n");
    for (let i = 0; i < lines.length; i++) {
        if (!lines[i]) continue;
        const c = lines[i].split("\t");
        if (c.length !== 12) die(`bad meta row: ${lines[i]}`);
        const idx = rules.length;
        const lineRule = c[4] !== "join";
        const keys = c[9] ? c[9].split("\x02").filter(Boolean) : [];
        const rule = {
            idx,
            id: c[0],
            cat: c[1],
            sev: c[2],
            name: c[3],
            kind: c[4],
            ont: c[5],
            agent: parseInt(c[6], 10) !== 0,
            glob: c[7],
            exc: c[8],
            keys,
            keyMatcher: keys.length > 1 ? new MultiMatcher(keys) : null,
            keySingle: keys.length === 1 ? keys[0] : "",
            vpath: c[10],
            hint: c[11],
            lineRule,
            fn: lineRule ? RULE_FNS[c[0]] : null,
            gid: -1,
            exid: -1,
        };
        if (lineRule && !rule.fn) die(`no implementation for rule ${rule.id}`);
        if (lineRule && !(rule.glob in GL)) die(`no compiled glob for ${rule.id} ${rule.glob}`);
        if (lineRule && rule.exc && !(rule.exc in GL)) die(`no compiled except for ${rule.id} ${rule.exc}`);
        rules.push(rule);
        ruleById.set(rule.id, idx);
    }
    if (!rules.length) die(`cannot read ${f}`);
}

function setOnly(s) {
    onlySet.clear();
    hasOnly = false;
    if (!s) return;
    const parts = s.split(",");
    for (let i = 0; i < parts.length; i++) {
        const t = trim(parts[i]);
        if (t) { onlySet.add(t); hasOnly = true; }
    }
}

function wantedRule(r) {
    return !hasOnly || onlySet.has(r.id) || onlySet.has(r.cat);
}

function wantedId(id) {
    const idx = ruleById.get(id);
    return idx !== undefined && wantedRule(rules[idx]);
}

function checkOnly() {
    const known = new Set();
    for (let i = 0; i < rules.length; i++) {
        known.add(rules[i].id);
        known.add(rules[i].cat);
    }
    for (const t of onlySet) {
        if (!known.has(t)) die(`--only names no rule or category: ${t}`);
    }
}

function globId(g) {
    let id = globIdMap.get(g);
    if (id === undefined) {
        id = globList.length;
        globIdMap.set(g, id);
        globList.push(GL[g]);
    }
    return id;
}

function buildActive() {
    activeRules = [];
    globList = [];
    globIdMap = new Map();
    classCache = new Map();
    for (let i = 0; i < rules.length; i++) {
        const r = rules[i];
        if (!r.lineRule || !wantedRule(r)) continue;
        r.gid = globId(r.glob);
        r.exid = r.exc ? globId(r.exc) : -1;
        activeRules.push(r);
    }
}

function ruleKeysForClass(r) {
    if (r.keys.length > 0) return r.keys;
    return PREFILTER_KEYS[r.id] || null;
}

function classRules(agent, maskBits) {
    const always = [];
    const rare = [];
    const rareKeysSet = new Set();
    for (let i = 0; i < activeRules.length; i++) {
        const r = activeRules[i];
        if (r.agent === agent && maskBits[r.gid] && (r.exid === -1 || !maskBits[r.exid])) {
            const ks = ruleKeysForClass(r);
            let isRare = ks !== null && ks.length > 0;
            if (isRare) {
                for (let k = 0; k < ks.length; k++) {
                    if (ks[k].length < 3) { isRare = false; break; }
                }
            }
            if (isRare) {
                rare.push(r);
                for (let k = 0; k < ks.length; k++) rareKeysSet.add(ks[k]);
            } else {
                always.push(r);
            }
        }
    }
    const rareMatcher = rare.length > 1 ? new MultiMatcher(Array.from(rareKeysSet)) : null;
    return { always, rare, rareMatcher };
}

function runRuleList(list, raw) {
    for (let i = 0; i < list.length; i++) {
        const r = list[i];
        if (r.keySingle) {
            if (raw.indexOf(r.keySingle) === -1) continue;
        } else if (r.keyMatcher) {
            if (!r.keyMatcher.test(raw)) continue;
        }
        if (!prefilter(r.id, raw)) continue;
        fctx.curRule = r.idx;
        if (!timingEnabled) {
            r.fn();
            continue;
        }
        const t0 = posix.now();
        r.fn();
        rtime.set(r.id, (rtime.get(r.id) || 0) + (posix.now() - t0));
    }
}

function scanFile(path, raw) {
    fileSet(path, raw);
    const agent = path.startsWith(".agent-work/");
    let sig = agent ? "a" : "t";
    let bits = null;
    for (let u = 0; u < globList.length; u++) {
        if (globList[u].test(path)) {
            sig += " " + u;
            if (!bits) bits = new Uint8Array(globList.length);
            bits[u] = 1;
        }
    }
    let cls = classCache.get(sig);
    if (cls === undefined) {
        cls = bits ? classRules(agent, bits) : { always: [], rare: [], rareMatcher: null };
        classCache.set(sig, cls);
    }
    if (cls.always.length) runRuleList(cls.always, raw);
    if (cls.rare.length) {
        if (!cls.rareMatcher || cls.rareMatcher.test(raw)) {
            runRuleList(cls.rare, raw);
        }
    }
}

// ---- Tree walking ----
const RE_SKIP_DIR = /^(\.git|\.agent-work|\.claude|tmp|logs|node_modules|corpus|test262|vendor|third_party|asan-out|worktrees)$/;
const RE_TOP_DIR = /^(src|tests|tools|examples|bench|android|docker|\.github|scripts)$/;
const RE_CODE_EXT = /\.(c|h|js|mjs|cjs|ts|sh|bash)$/;
const RE_SPECIAL_FILE = /^(tests\/[^/]+\.txt|tools\/[^/]+\.(tsv|txt)|README\.md|build\.sh)$/;
const RE_TOP_FILE = /\.(sh|md|d\.ts)$/;

function listDirSafe(d) {
    try {
        return file.readDir(d);
    } catch {
        return [];
    }
}

function walk(root, rel, paths, cand) {
    const entries = listDirSafe(rel ? `${root}/${rel}` : root);
    for (let i = 0; i < entries.length; i++) {
        const e = entries[i];
        if (e.isSymlink) continue;
        const p = rel ? `${rel}/${e.name}` : e.name;
        if (e.isDir) {
            if (RE_SKIP_DIR.test(e.name) || e.name.startsWith(".obj") || (!rel && e.name.startsWith(".") && e.name !== ".github")) continue;
            if (e.name === "__pycache__") { paths.push(p); continue; }
            if (!rel && !RE_TOP_DIR.test(e.name)) continue;
            walk(root, p, paths, cand);
        } else if (e.isFile) {
            paths.push(p);
            if (!RE_CODE_EXT.test(e.name) && !RE_SPECIAL_FILE.test(p)) continue;
            if (!rel && !RE_TOP_FILE.test(e.name)) continue;
            cand.push(p);
        }
    }
}

function agentSh(root, rel, depth, cand) {
    const entries = listDirSafe(`${root}/${rel}`);
    for (let i = 0; i < entries.length; i++) {
        const e = entries[i];
        if (e.isSymlink) continue;
        const p = `${rel}/${e.name}`;
        if (e.isFile && /\.(sh|bash)$/.test(e.name)) cand.push(p);
        else if (e.isDir && depth > 0) agentSh(root, p, depth - 1, cand);
    }
}

function pathPrefix(root) {
    const cwd = sys.cwd().replace(/\/$/, "");
    return root === cwd ? "" : `${root}/`;
}

function walkAll(root) {
    const pfx = pathPrefix(root);
    const paths = [];
    const cand = [];
    walk(root, "", paths, cand);
    agentSh(root, ".agent-work", 0, cand);
    agentSh(root, ".agent-work/manual-run", 0, cand);
    const awEntries = listDirSafe(`${root}/.agent-work`);
    for (let i = 0; i < awEntries.length; i++) {
        if (awEntries[i].isDir && awEntries[i].name.startsWith("work")) {
            agentSh(root, `.agent-work/${awEntries[i].name}/tmp`, 3, cand);
        }
    }
    const files = [];
    const sizes = [];
    let skippedBig = 0;
    for (let i = 0; i < cand.length; i++) {
        const p = cand[i];
        let st;
        try { st = file.stat(`${pfx}${p}`); } catch { continue; }
        if (st.size > 1536 * 1024) { skippedBig++; continue; }
        files.push(p);
        sizes.push(st.size);
    }
    return { paths, files, sizes, skippedBig };
}

function walkAux(dir, rel, depth, pre, aux) {
    const entries = listDirSafe(dir);
    for (let i = 0; i < entries.length; i++) {
        const e = entries[i];
        if (e.isDir && depth < 1 && !/^(work|sweep|static|tmp|logs|asan|corpus|node_modules|prettier|android|bench|\.)/.test(e.name)) {
            walkAux(`${dir}/${e.name}`, `${rel}${e.name}/`, depth + 1, pre, aux);
        } else if (e.isFile && e.name.endsWith(".sh")) {
            const r = slurpSafe(`${dir}/${e.name}`);
            if (r.ok && r.text.length < 1536 * 1024) aux.push({ path: `${pre}/${rel}${e.name}`, text: r.text });
        }
    }
}

function initJoinContext(root, aw, walked) {
    joinReset();
    jctx.root = root;
    jctx.rootPfx = pathPrefix(root);
    jctx.agentTree = /\/\.agent-work\/work[^/]*$/.test(root);
    jctx.files = walked.files.slice();
    jctx.paths = walked.paths.slice();
    for (let i = 0; i < walked.files.length; i++) jctx.have.add(walked.files[i]);
    const parent = root.replace(/\/[^/]+$/, "");
    let pre;
    if (aw.startsWith(root + "/")) pre = aw.slice(root.length + 1);
    else pre = aw === parent ? ".." : "AW";
    if (aw) walkAux(aw, "", 0, pre, jctx.aux);
    if (file.exists(`${root}/.obj/cov/map.tsv`)) {
        const s = slurpSafe(`${root}/.obj/cov/map.tsv`).text;
        const nl = s.indexOf("\n");
        jctx.covHead = nl !== -1 ? s.slice(0, nl) : s;
    }
    if (aw && file.exists(`${aw}/merges.tsv`)) {
        jctx.covMerges = slurpSafe(`${aw}/merges.tsv`).text;
    }
    if (!aw) return;
    jctx.haveGit = true;
    try {
        const res = sys.exec("git", ["-C", root, "ls-files", "-co", "--exclude-standard", "-z"], {
            timeoutMs: 30000,
            maxBuffer: 64 << 20,
            stderr: "ignore",
        });
        if (res.code === 0 && !res.timedOut && typeof res.stdout === "string") {
            const parts = res.stdout.split("\0");
            for (let i = 0; i < parts.length; i++) {
                const p = parts[i];
                if (p && p.toLowerCase().endsWith(".md") && file.exists(`${root}/${p}`)) jctx.gitFiles.push(p);
            }
        }
    } catch {}
}

// ---- Worker modes ----
function runLocal(root, walked) {
    const pfx = pathPrefix(root);
    const lineRes = new Map();
    let unitsTotal = 0;
    let nread = 0;
    for (let i = 0; i < walked.files.length; i++) {
        const r = slurpSafe(`${pfx}${walked.files[i]}`);
        if (!r.ok) continue;
        unitsTotal += u16len(r.text);
        nread++;
        clearFindings();
        scanFile(walked.files[i], r.text);
        if (fctx.findings.length) lineRes.set(i, fctx.findings.slice());
    }
    return { lineRes, unitsTotal, nread, r18Pre: null, e03Pre: null };
}

const RE_TEST_R18 = /\.(js|mjs|c)$/;
const RE_TEST_JS = /\.(js|mjs)$/;

function linesWorker(root, inp, outp) {
    timingEnabled = true;
    rtime.clear();
    const pfx = pathPrefix(root);
    const lines = file.readFile(inp).split("\n");
    const out = [];
    let units = 0, nread = 0;
    const wantD01 = wantedId("D01");
    const wantE03 = wantedId("E03") || wantedId("E06") || wantedId("E09") || wantedId("E08");
    for (let i = 0; i < lines.length; i++) {
        if (!lines[i]) continue;
        const tab = lines[i].indexOf("\t");
        const idx = lines[i].slice(0, tab);
        const rel = lines[i].slice(tab + 1);
        const r = slurpSafe(`${pfx}${rel}`);
        if (!r.ok) continue;
        units += u16len(r.text);
        nread++;
        clearFindings();
        scanFile(rel, r.text);
        for (let k = 0; k < fctx.findings.length; k++) {
            const f = fctx.findings[k];
            out.push(`F\t${idx}\t${f.rule}\t${f.line}\t${f.snip}`);
        }
        if (rel.startsWith("tests/")) {
            if (wantD01 && !rel.startsWith("tests/agent/") && RE_TEST_R18.test(rel)) {
                out.push(`R\t${idx}\t${r18Mask(rel, r.text)}`);
            }
            if (wantE03 && RE_TEST_JS.test(rel)) {
                const hits = e03ScanFile(rel, r.text);
                if (hits) {
                    for (let k = 0; k < hits.length; k++) {
                        out.push(`${hits[k][0]}\t${idx}\t${hits[k][1]}\t${hits[k][2]}`);
                    }
                }
            }
        }
    }
    out.push(`U\t${units}\t${nread}`);
    for (const [k, v] of rtime) out.push(`T\t${k}\t${Math.round(v)}`);
    file.writeFile(outp, out.join("\n") + "\n");
    return 0;
}

function joinsWorker(root, listp, outp, only) {
    const files = [];
    const lines = file.readFile(listp).split("\n");
    for (let i = 0; i < lines.length; i++) {
        if (!lines[i]) continue;
        const tab = lines[i].indexOf("\t");
        files.push(lines[i].slice(tab + 1));
    }
    initJoinContext(root, "", { files, paths: [] });
    setOnly(only);
    const out = [];
    jctx.isWanted = wantedId;
    jctx.emitResult = (id, p, ln, snip, sev) => {
        const r = ruleById.get(id);
        out.push(`J\t${r}\t${p}\t${ln}\t${snip}\t${sev || rules[r].sev}`);
    };
    runJoins(JOINS_C);
    for (const [k, v] of jctx.jtime) out.push(`T\t${k}\t${Math.round(v)}`);
    out.push("E");
    file.writeFile(outp, out.join("\n") + "\n");
    return 0;
}

function startShards(root, walked, jobs, only, tmp) {
    file.makeDir(tmp, { recursive: true });
    const items = [];
    for (let i = 0; i < walked.files.length; i++) {
        const wt = walked.sizes[i] * (/\.[ch]$/.test(walked.files[i]) ? 12 : 1) + 2048;
        items.push({ i, wt });
    }
    items.sort((a, b) => (b.wt !== a.wt ? b.wt - a.wt : a.i - b.i));
    const weights = new Float64Array(jobs);
    const buckets = Array.from({ length: jobs }, () => []);
    for (let k = 0; k < items.length; k++) {
        let best = 0;
        for (let j = 1; j < jobs; j++) if (weights[j] < weights[best]) best = j;
        weights[best] += items[k].wt;
        buckets[best].push(`${items[k].i}\t${walked.files[items[k].i]}`);
    }
    const procs = [];
    for (let j = 0; j < jobs; j++) {
        const inPath = `${tmp}/in${j + 1}`;
        const outPath = `${tmp}/out${j + 1}`;
        file.writeFile(inPath, buckets[j].length ? buckets[j].join("\n") + "\n" : "");
        procs.push({
            id: j + 1,
            outPath,
            proc: spawnSelf(["__lines", root, inPath, outPath, only]),
        });
    }
    return procs;
}

async function finishShardsKeep(procs, tmp) {
    const waits = await Promise.all(procs.map((p) => p.proc.wait()));
    let bad = false;
    for (let j = 0; j < waits.length; j++) {
        if (waits[j].code !== 0) {
            writeErr(`sweep: line shard ${procs[j].id} failed (rc ${waits[j].code})`);
            bad = true;
        }
    }
    if (bad) return { ok: false, lineRes: new Map(), unitsTotal: 0, nread: 0, r18Idx: null, e03Pre: null };
    const lineRes = new Map();
    const r18Idx = new Map();
    const e03Pre = new Map();
    let unitsTotal = 0, nread = 0;
    for (let j = 0; j < procs.length; j++) {
        const r = slurpSafe(procs[j].outPath);
        if (!r.ok) die(`cannot read ${procs[j].outPath}`);
        const lines = r.text.split("\n");
        for (let i = 0; i < lines.length; i++) {
            if (!lines[i]) continue;
            const c = lines[i].split("\t");
            const tag = c[0];
            if (tag === "F") {
                const idx = parseInt(c[1], 10);
                let arr = lineRes.get(idx);
                if (!arr) { arr = []; lineRes.set(idx, arr); }
                arr.push({ rule: parseInt(c[2], 10), line: parseInt(c[3], 10), snip: c[4] || "" });
            } else if (tag === "R") {
                r18Idx.set(parseInt(c[1], 10), parseInt(c[2], 10));
            } else if (tag === "E3" || tag === "E6" || tag === "E9" || tag === "E8") {
                const idx = parseInt(c[1], 10);
                let arr = e03Pre.get(idx);
                if (!arr) { arr = []; e03Pre.set(idx, arr); }
                arr.push([tag, parseInt(c[2], 10), c[3] || ""]);
            } else if (tag === "U") {
                unitsTotal += parseInt(c[1], 10);
                nread += parseInt(c[2], 10);
            } else if (tag === "T") {
                rtime.set(c[1], (rtime.get(c[1]) || 0) + parseInt(c[2], 10));
            }
        }
    }
    return { ok: true, lineRes, unitsTotal, nread, r18Idx, e03Pre };
}

function startJoinsWorker(root, walked, only, tmp) {
    const listp = `${tmp}/jlist`;
    const outp = `${tmp}/jout`;
    const srcLines = [];
    for (let i = 0; i < walked.files.length; i++) {
        if (walked.files[i].startsWith("src/")) srcLines.push(`${i}\t${walked.files[i]}`);
    }
    file.writeFile(listp, srcLines.join("\n") + "\n");
    return { outp, proc: spawnSelf(["__joins", root, listp, outp, only]) };
}

async function finishJoinsWorker(jw) {
    const res = await jw.proc.wait();
    if (res.code !== 0) die(`the join worker failed (rc ${res.code})`);
    const r = slurpSafe(jw.outp);
    if (!r.ok) die("the join worker output is incomplete");
    const lines = r.text.split("\n");
    let done = false;
    for (let i = 0; i < lines.length; i++) {
        if (!lines[i]) continue;
        const c = lines[i].split("\t");
        if (c[0] === "J") addResult(parseInt(c[1], 10), c[2], parseInt(c[3], 10), c[4] || "", c[5] || "");
        else if (c[0] === "T") jctx.jtime.set(c[1], parseInt(c[2], 10));
        else if (c[0] === "E") done = true;
    }
    if (!done) die("the join worker output is incomplete");
}

// ---- Results & sorting ----
function sevrank(s) {
    return s === "high" ? 0 : (s === "med" || s === "medium") ? 1 : s === "low" ? 2 : 3;
}

function resultsReset() {
    results = [];
    seqCounter = 0;
}

function addResult(ruleIdx, path, line, snip, sev = "") {
    const s = sev || rules[ruleIdx].sev;
    results.push({
        rule: ruleIdx,
        file: path,
        line,
        snip,
        sev: s,
        rank: sevrank(s),
        id: rules[ruleIdx].id,
        seq: seqCounter++,
    });
}

function sortResults() {
    results.sort((a, b) => {
        if (a.rank !== b.rank) return a.rank - b.rank;
        if (a.id !== b.id) return a.id < b.id ? -1 : 1;
        if (a.file !== b.file) return a.file < b.file ? -1 : 1;
        if (a.line !== b.line) return a.line - b.line;
        return a.seq - b.seq;
    });
    return results;
}

// ---- Baseline ----
function normKey(s) {
    return trim(s.replace(/\s+/g, " ").replace(/\b[0-9]+\b/g, "0"));
}

function keyText(ruleId, snip) {
    if (ruleId === "D01") return snip.replace(/ missing: .*$/, " rule18 gaps");
    return normKey(snip);
}

function makeKeys(list) {
    const seen = new Map();
    const out = [];
    for (let i = 0; i < list.length; i++) {
        const id = rules[list[i].rule].id;
        const k = `${id}\t${list[i].file}\t${keyText(id, list[i].snip)}`;
        const n = (seen.get(k) || 0) + 1;
        seen.set(k, n);
        out.push(`${k}\t#${n}`);
    }
    return out;
}

function baseKey(c) {
    return `${c[0]}\t${c[1]}\t${c[0] === "D01" ? keyText("D01", c[2]) : c[2]}\t${c[3]}`;
}

function parseBaseline(lines) {
    const set = new Set();
    const why = new Map();
    for (let i = 0; i < lines.length; i++) {
        if (!lines[i]) continue;
        const c = lines[i].split("\t");
        const k = baseKey(c);
        set.add(k);
        if (c.length > 4) why.set(k, c.slice(4).join(" "));
    }
    return { set, why };
}

function updateBaseline(lines, curKeys) {
    const cur = new Set(curKeys);
    const base = new Set();
    const out = [];
    let kept = 0, dropped = 0, over = 0;
    for (let i = 0; i < lines.length; i++) {
        if (!lines[i]) continue;
        const c = lines[i].split("\t");
        const k = baseKey(c);
        base.add(k);
        if (cur.has(k) || /^justified: \S/.test(c.slice(4).join(" "))) {
            out.push(c.length > 4 ? `${k}\t${c.slice(4).join("\t")}` : k);
            kept++;
        } else {
            dropped++;
        }
    }
    for (let i = 0; i < curKeys.length; i++) if (!base.has(curKeys[i])) over++;
    return { text: out.length ? out.join("\n") + "\n" : "", kept, dropped, over };
}

function fileFilter(spec) {
    let items;
    if (spec.startsWith("@")) {
        const s = slurpSafe(spec.slice(1)).text;
        items = s.split(/\s+/);
    } else {
        items = spec.split(",");
    }
    const fset = new Set();
    const sc = new Set();
    for (let i = 0; i < items.length; i++) {
        const s = trim(items[i]).replace(/^\.\//, "");
        if (!s) continue;
        fset.add(s);
        const m = /^(?:src\/modules|tests)\/([^/]+)\//.exec(s);
        if (m) sc.add(m[1]);
    }
    results = results.filter((r) => {
        if (fset.has(r.file)) return true;
        for (const m of sc) {
            if (r.file.startsWith(`src/modules/${m}/`) || r.file.startsWith(`tests/${m}`)) return true;
        }
        return false;
    });
}

function readLinesSafe(p) {
    const r = slurpSafe(p);
    if (!r.ok || !r.text) return [];
    return r.text.split("\n");
}

function writeOutputs(out, full, update, root, t0, phases, statusLines, samples, nfile, nread, unitsTotal, skippedBig) {
    file.makeDir(`${out}/by-rule`, { recursive: true });
    const keys = makeKeys(results);
    const prevLines = readLinesSafe(`${out}/last-keys.tsv`);
    const prev = new Set();
    let hasPrev = false;
    for (const l of prevLines) {
        if (!l) continue;
        prev.add(baseKey(l.split("\t")));
        hasPrev = true;
    }
    const prevCounts = new Map();
    for (const l of readLinesSafe(`${out}/last-counts.tsv`)) {
        if (!l) continue;
        const c = l.split("\t");
        prevCounts.set(c[0], parseInt(c[1], 10));
    }
    const hdr = "rule\tsev\tfile\tline\tsnippet\thint\n";
    const allRows = [];
    const deltaRows = [];
    const deltaIdx = [];
    const byRule = Array.from({ length: rules.length }, () => []);
    const counts = new Int32Array(rules.length);
    for (let i = 0; i < results.length; i++) {
        const x = results[i];
        const r = rules[x.rule];
        const snip = x.snip.replace(/\t/g, " ");
        const row = `${r.id}\t${x.sev}\t${x.file}\t${x.line}\t${snip}\t${r.hint}`;
        allRows.push(row);
        byRule[x.rule].push(row);
        counts[x.rule]++;
        if (hasPrev && !prev.has(keys[i])) {
            deltaRows.push(row);
            deltaIdx.push(i);
        }
    }
    file.writeFile(`${out}/findings.tsv`, hdr + allRows.join("\n") + "\n");
    file.writeFile(`${out}/delta.tsv`, hdr + deltaRows.join("\n") + (deltaRows.length ? "\n" : ""));
    for (let r = 0; r < rules.length; r++) {
        file.writeFile(`${out}/by-rule/${rules[r].id}.tsv`, hdr + (byRule[r].length ? byRule[r].join("\n") + "\n" : "\n"));
    }
    if (jctx.haveR18) file.writeFile(`${out}/rule18.tsv`, jctx.r18Tsv);

    let note = "none";
    const bp = `${out}/baseline.tsv`;
    if (file.exists(bp)) {
        const bl = readLinesSafe(bp);
        const { set, why } = parseBaseline(bl);
        let over = 0, gone = 0, bad = 0;
        const curSet = new Set(keys);
        for (const k of keys) if (!set.has(k)) over++;
        for (const k of set) if (!curSet.has(k)) gone++;
        for (const w of why.values()) if (!/^justified: \S.{9,}/.test(w)) bad++;
        note = `${set.size} rows (${why.size} justified${bad ? `, ${bad} with a 5th column that is not 'justified: <reason>'` : ""}), ${over} findings not in it, ${gone} rows fixed`;
        if (update && full) {
            const u = updateBaseline(bl, keys);
            file.writeFile(bp, u.text);
            note += ` (shrunk to ${u.kept} rows, ${u.dropped} dropped${u.over ? `; ${u.over} findings not in it stay out, shrink-only` : ""})`;
        }
    } else if (update && full) {
        file.writeFile(bp, keys.join("\n") + "\n");
        note = `created with ${results.length} rows`;
    }

    file.writeFile(`${out}/status.txt`, statusLines.join("\n") + "\n");
    const ms = posix.now() - t0;
    const iso = new Date().toISOString().slice(0, 19);
    const s1 = [];
    s1.push(`sweep ${iso}Z  ${Math.round(ms)} ms  ${nread} files ${Math.round(unitsTotal / 1048576)} MB  ${results.length} findings (${deltaIdx.length} new)${full ? "" : "  PARTIAL (--only/--files)"}`);
    const phStr = phases.map(([name, t]) => `${name} ${Math.round(t)}`).join(", ");
    const timing = [];
    for (const [k, v] of jctx.jtime) timing.push([k, v]);
    for (const [k, v] of rtime) timing.push([k, v]);
    timing.sort((a, b) => (Math.round(b[1]) !== Math.round(a[1]) ? Math.round(b[1]) - Math.round(a[1]) : (a[0] < b[0] ? 1 : -1)));
    const slow = timing.slice(0, 4).map(([k, v]) => `${k} ${Math.round(v)}`).join(" ");
    s1.push(`phases: ${phStr}  slowest: ${slow}  baseline: ${note}`);
    s1.push("RULES (sev id name count delta), worst first:");
    const nonZero = [];
    for (let r = 0; r < rules.length; r++) if (counts[r]) nonZero.push(r);
    nonZero.sort((a, b) => {
        const ra = sevrank(rules[a].sev), rb = sevrank(rules[b].sev);
        if (ra !== rb) return ra - rb;
        if (counts[a] !== counts[b]) return counts[b] - counts[a];
        return a - b;
    });
    for (let i = 0; i < nonZero.length && i < 32; i++) {
        const r = nonZero[i];
        const ru = rules[r];
        const deltaStr = prevCounts.has(ru.id) ? `  ${counts[r] - prevCounts.get(ru.id) >= 0 ? "+" : ""}${counts[r] - prevCounts.get(ru.id)}` : "";
        s1.push(`  ${ru.sev.padEnd(4)} ${ru.id.padEnd(4)} ${ru.name.padEnd(26)}${String(counts[r]).padStart(6)}${deltaStr}`);
    }
    if (nonZero.length > 32) s1.push(`  ... ${nonZero.length - 32} more rules in sweep.json`);
    const zero = rules.filter((_, i) => !counts[i]).map((r) => r.id).join(" ");
    s1.push(`  zero: ${zero || "-"}`);
    let anyObjTotal = 0;
    for (const m of jctx.metricsList) anyObjTotal += m.any + m.obj;
    s1.push(`metrics: dyna:file ${jctx.mfHave ? `${jctx.mfSync} sync/${jctx.mfAsync} async` : "?"}, any+object ${anyObjTotal}`);
    s1.push("STATUS (status.txt):");
    let nn = 0;
    for (let i = 0; i < statusLines.length && nn < 11; i++) {
        if (/^(ISSUES appended|ledger|patches|git status|brew|stray|defects baseline|bugs\.tsv|conflict markers)/.test(statusLines[i]) || /^  (defects-scan|static-checks|dod_scan)/.test(statusLines[i])) {
            s1.push(`  ${u16head(trim(statusLines[i]), 150)}`);
            nn++;
        }
    }
    s1.push("NEWEST (delta first, then most recently modified files):");
    const newest = newestList(root, deltaIdx, results);
    for (const k of newest) {
        const x = results[k];
        s1.push(`  ${rules[x.rule].id} ${x.file}:${x.line}  ${u16head(x.snip, 90)}`);
    }
    file.writeFile(`${out}/SUMMARY.txt`, s1.slice(0, 60).join("\n") + "\n");
    sweepJson(`${out}/sweep.json`, {
        full, ms, phases, nfile, bytes: unitsTotal, skippedBig,
        timing, findingsCount: results.length, newCount: deltaIdx.length, baselineNote: note,
        rules, counts, prevCounts,
        metricsList: jctx.metricsList, mfHave: jctx.mfHave, mfSync: jctx.mfSync, mfAsync: jctx.mfAsync,
        haveR18: jctx.haveR18, r18Rows: jctx.r18Rows, statusLines,
    });
    if (samples > 0) writeSamples(`${out}/samples.txt`, root, samples, rules, results, jctx.have);
    if (full) {
        file.writeFile(`${out}/last-keys.tsv`, keys.join("\n") + "\n");
        file.writeFile(`${out}/last-counts.tsv`, rules.map((r, i) => `${r.id}\t${counts[i]}`).join("\n") + "\n");
    }
    return deltaIdx.length;
}

// ---- Selftest ----
function runOne(ids, path, raw) {
    setOnly(ids);
    buildActive();
    clearFindings();
    scanFile(path, raw);
    return fctx.findings.length;
}

function analyzeMem(ids, pairs) {
    joinReset();
    jctx.memMode = true;
    resultsReset();
    setOnly(ids);
    buildActive();
    for (let i = 0; i < pairs.length; i++) {
        const [p, text] = pairs[i];
        jctx.mem.set(p, text);
        jctx.have.add(p);
        jctx.files.push(p);
        jctx.paths.push(p);
    }
    for (let i = 0; i < jctx.files.length; i++) {
        clearFindings();
        scanFile(jctx.files[i], jctx.mem.get(jctx.files[i]));
        for (const fn of fctx.findings) addResult(fn.rule, jctx.files[i], fn.line, fn.snip, "");
    }
    jctx.isWanted = wantedId;
    jctx.emitResult = (id, p, ln, snip, sev) => addResult(ruleById.get(id), p, ln, snip, sev);
    runJoins([...JOINS_MAIN, ...JOINS_C]);
    sortResults();
}

function selftestTmp(name) {
    let base = sys.getEnv("TMPDIR") || `${sys.cwd()}/tmp`;
    base = base.replace(/\/$/, "");
    return `${base}/${name}.${sys.pid()}`;
}

async function selftest(dir) {
    const t0 = posix.now();
    let checks = 0, fails = 0;
    const check = (ok, msg) => {
        checks++;
        if (!ok) { fails++; print(`FAIL ${msg}`); }
    };
    const readRecords = (f) => {
        const r = slurpSafe(f);
        const recs = r.ok ? r.text.split("\n").filter(Boolean).map((x) => x.replace(/\x1d/g, "\n")) : [];
        check(r.ok && recs.length > 0, `cannot read ${f}`);
        return recs;
    };
    const resultsSig = (rIdx) => fctx.findings.filter((x) => x.rule === rIdx).map((x) => `${x.line}:${x.snip}\n`).join("");
    const countResults = (id) => results.filter((x) => rules[x.rule].id === id).length;
    const snips = () => u16head(results.slice(0, 4).map((x) => `${rules[x.rule].id} ${x.snip} | `).join(""), 200);

    let got = runOne("F01,F04,F05,F20", ".agent-work/work9/tmp/z.sh", "#!/bin/bash\nsed -i 's/a/b/' f\nhead -n -2 f\nrsync -a a b\n");
    check(got === 1 && rules[fctx.findings[0].rule].id === "F20", `agent-script scope: only F20 may see .agent-work scripts; got ${got}`);
    got = runOne("F01,F04,F05,F20", ".agent-work/work9/tmp/export/tools/z.sh", "rsync -a a b\n");
    check(got === 0, `agent-script scope: copied repo trees are excluded; got ${got}`);

    const hasPos = new Set();
    const hasNeg = new Set();
    const covered = new Set();
    const fx = readRecords(`${dir}/sweep/fixtures.dat`);
    for (let i = 0; i < fx.length; i++) {
        const c = fx[i].split("\x1f");
        if (!ruleById.has(c[0])) { check(false, `fixture for unknown rule ${c[0]}`); continue; }
        got = runOne(c[0], c[2], c[3]);
        const kind = c[1];
        if (kind === "pos") hasPos.add(c[0]);
        if (kind === "neg") hasNeg.add(c[0]);
        const r = rules[ruleById.get(c[0])];
        check(kind === "pos" || kind === "jsPos" ? got > 0 : got === 0, `${c[0]} ${r.name} ${kind} (${got} hits): ${u16head(normSnip(c[3]), 140)}`);
        if (kind !== "pos") continue;
        const sig = resultsSig(r.idx);
        runOne(r.cat, c[2], c[3]);
        check(resultsSig(r.idx) === sig, `--only ${r.cat} differs from --only ${c[0]}`);
    }

    const fxj = readRecords(`${dir}/sweep/fixtures-joins.dat`);
    for (let i = 0; i < fxj.length; i++) {
        const f = fxj[i].split("\x1f");
        const id = f[0], kind = f[1];
        const pairs = [];
        for (let k = 2; k + 1 < f.length; k += 2) pairs.push([f[k], f[k + 1]]);
        analyzeMem(id, pairs);
        got = countResults(id);
        covered.add(id);
        if (kind === "pos") { hasPos.add(id); check(got > 0, `${id} pos (${got} hits): ${snips()}`); }
        else if (kind === "neg") { hasNeg.add(id); check(got === 0, `${id} neg (${got} hits): ${snips()}`); }
        else {
            const want = parseInt(kind.slice(4), 10);
            check(want ? got === want : got === 0, `${id} via fixture: want ${want} got ${got}: ${snips()}`);
        }
    }

    let nline = 0, njoin = 0;
    for (const r of rules) {
        if (r.lineRule) { nline++; check(hasPos.has(r.id) && hasNeg.has(r.id), `${r.id} needs pos and neg fixtures`); }
        else { njoin++; check(covered.has(r.id), `${r.id} has no join fixture`); }
    }

    const iq = "## QUEUE (in place)\n### NEXT a 2026-11-20\n## A. Old\n## F18 OPEN 2026-11-15 old item\n## MERGE 2026-11-28: appended\nUNCONFIRMED: 2026-11-27 note\n";
    const ap = issuesAfterQueue(iq, 2);
    check(ap.length === 2 && ap[0].line === 5 && ap[1].line === 6, "R5 issues_after_queue: want lines 5,6");
    check(issuesAfterQueue("## QUEUE\n### NEXT x 2026-11-28\n## A. Old\n", 2).length === 0, "R5 flagged an in-queue item");
    joinReset();

    // Baseline selftest
    const dIdx = ruleById.get("D01");
    const k1 = makeKeys([{ rule: dIdx, file: "tests/z", snip: "z missing: interrupt,fuzz" }, { rule: dIdx, file: "tests/y", snip: "y missing: fuzz" }]);
    const k2 = makeKeys([{ rule: dIdx, file: "tests/z", snip: "z missing: fuzz" }]);
    check(k1[0] === k2[0] && k1[0] !== k1[1], "D01 must be keyed by module, not by its missing set");
    let u = updateBaseline(["D01\ttests/z\tz missing: interrupt,fuzz\t#1", "D01\ttests/q\tq missing: gc\t#1"], k2);
    check(u.text === k2[0] + "\n" && u.dropped === 1 && u.over === 0, `old D01 baseline rows must migrate to the module key: ${u.text}`);
    const bl = [
        "A\tf\ts\t#1\tjustified: unreachable, callers guard it",
        "B\tf\ts\t#1",
        "C\tf\ts\t#1",
        "D\tf\ts\t#1\tnote: not a justification",
    ];
    const pb = parseBaseline(bl);
    const ck = ["B\tf\ts\t#1", "E\tf\ts\t#1"];
    u = updateBaseline(bl, ck);
    const u1 = bl[0] + "\n" + bl[1] + "\n";
    check(u.text === u1 && u.dropped === 2 && u.over === 1 && pb.set.size === 4, `baseline update: ${u.text}`);
    u = updateBaseline(u.text.split("\n"), ck);
    check(u.text === u1 && u.dropped === 0, `baseline update is not idempotent: ${u.text}`);
    check(updateBaseline(["B\tf\ts\t#1"], []).text === "", "baseline update keeps a fixed row when no finding remains");

    // Shards selftest
    {
        const tmp = selftestTmp("sweep-selftest");
        file.makeDir(`${tmp}/root/src/modules/z`, { recursive: true });
        file.makeDir(`${tmp}/root/tools`, { recursive: true });
        file.writeFile(`${tmp}/root/src/modules/z/z-a.c`, "void g(size_t k){ void* p = alloca(k); }\n#if 0\nint x;\n#endif\n");
        file.writeFile(`${tmp}/root/tools/z.sh`, "#!/bin/bash\nsed -i 's/a/b/' f\n");
        const w = { files: ["src/modules/z/z-a.c", "tools/z.sh", "tools/gone.sh"], sizes: [60, 30, 10] };
        setOnly("");
        buildActive();
        const fmt = (m) => [0, 1, 2].map((idx) => (m.get(idx) || []).map((x) => `${x.rule} ${x.line} ${x.snip}\n`).join("")).join("|");
        const want = fmt(runLocal(`${tmp}/root`, w).lineRes);
        const procs = startShards(`${tmp}/root`, w, 3, "", `${tmp}/shards`);
        const sh = await finishShardsKeep(procs, `${tmp}/shards`);
        const shGot = fmt(sh.lineRes);
        check(sh.ok && shGot === want && want.includes(`${ruleById.get("A01")} 1 `) && want.includes(`${ruleById.get("A07")} 2 `), `line shards must give the in-process findings: ${shGot} want ${want}`);
        file.removeAll(tmp);
    }

    // Units selftest
    check(sevrank("high") === 0 && sevrank("medium") === 1 && sevrank("med") === 1 && sevrank("low") === 2 && sevrank("info") === 3, "severity ranks");
    const sU = "\u00e9".repeat(150) + "x".repeat(60);
    check(u16head(sU, 200).length === 200 && u16len(sU) === 210, "snippet cut counts UTF-16 units, not bytes");
    check(u16head("ab\u{1F600}cd", 3) === "ab" && u16len("\u{1F600}") === 2, "a 4-byte character is two units");
    check(normSnip("  a\t\u00a0 b\r\n") === "a b", "snippet whitespace includes NBSP");
    const mGot = mask('a "x//y" /* c\nd */ e // f\n\'q\\\nr\' z', 1);
    check(mGot === 'a "    "     \n     e     \n\'  \n \' z', `C mask of strings, comments and a continued literal: [${mGot}]`);
    check(mask("/*\u00e9*/x", 1) === "     x" && mask("/*\u00e9*/x", 0) === "      x", "mask width in units and in bytes");

    resultsReset();
    addResult(ruleById.get("F19"), "b", 1, "m", "");
    addResult(ruleById.get("A01"), "a", 1, "low", "");
    addResult(ruleById.get("A26"), "z", 9, "h", "");
    addResult(ruleById.get("F06"), "a", 10, "ten", "");
    addResult(ruleById.get("F06"), "a", 9, "nine", "");
    sortResults();
    const ordGot = results.map((x) => x.snip).join("");
    check(ordGot === "hninetenmlow", `order is severity, rule, file, numeric line: ${ordGot}`);
    fileFilter("./z");
    sortResults();
    check(results.length === 1 && results[0].snip === "h", "--files keeps only the named file");
    check(runOne("F07", "tools/z.sh", "my-python -V\nx.python3 -V\n") === 0, "F07 ignores a name that only ends in python");
    check(runOne("F07", "tools/z.sh", "/usr/bin/python3 -V\n") === 1, "F07 sees an absolute interpreter path");

    // Walk selftest
    {
        const tmp = selftestTmp("sweep-walk");
        const root = `${tmp}/r`;
        file.makeDir(`${root}/src/b`, { recursive: true });
        file.makeDir(`${root}/src/b-c`, { recursive: true });
        file.makeDir(`${root}/src/tmp`, { recursive: true });
        file.makeDir(`${root}/other`, { recursive: true });
        file.makeDir(`${root}/tools/__pycache__`, { recursive: true });
        for (const rel of ["src/b/z.c", "src/b-c/a.c", "src/tmp/no.c", "other/no.c", "src/x.py", "top.js", "top.sh", "top.d.ts"]) {
            file.writeFile(`${root}/${rel}`, "");
        }
        file.symlink("b/z.c", `${root}/src/link.c`);
        const w = walkAll(root);
        const fStr = w.files.join(" ") + " ";
        check(fStr === "src/b/z.c src/b-c/a.c top.d.ts top.sh ", `walk order and filters: ${fStr}`);
        const pStr = w.paths.join(" ") + " ";
        check(pStr.includes("tools/__pycache__ ") && pStr.includes("src/x.py ") && !pStr.includes("link.c"), `walk path list: ${pStr}`);
        file.removeAll(tmp);

        // Review selftest
        file.makeDir(tmp, { recursive: true });
        file.writeFile(`${tmp}/a`, "x\n");
        file.writeFile(`${tmp}/b`, "x\n");
        const nl = newestList(tmp, [0], [{ file: "a" }, { file: "b" }]);
        check(nl.length === 2 && nl[0] === 0 && nl[1] === 1, "NEWEST lists a new finding once");
        file.removeAll(tmp);
    }

    check(runOne("A26", "src/modules/z/z-a.c", "static int dec(src_t* s, out_t* o){\n    uint32_t n;\n    rd_u32(wrap(&n));\n    o->v = malloc(n * 8);\n    return 0;\n}\n") === 1, "A26 sees an out-parameter inside a nested call");
    check(runOne("F18", "tools/z.sh", "a\r\n=======\r\nb\r\n") === 1, "F18 sees a marker in a CRLF file");
    analyzeMem("C01", [[
        "src/modules/file/file.d.ts",
        'declare module "dyna:file" {\n    function a(): AsyncIterableIterator<string>;\n    function b(): Promise<void>;\n    function c(): PromiseLike<void>;\n}\n',
    ]]);
    metrics();
    check(jctx.mfAsync === 2 && jctx.mfSync === 1, `dyna:file metric: ${jctx.mfSync} sync/${jctx.mfAsync} async`);
    joinReset();

    // Kernels selftest
    const fns = splitFns("struct s { int a; }; int v; static int g(int z) {\n    { z; }\n}\n");
    check(fns.length === 1 && fns[0].name === "g" && fns[0].hdr === "static int g(int z)" && fns[0].params === "int z" && fns[0].open === 48 && fns[0].close === 61, "split_fns header starts after the last top-level ';' or '}'");
    const pad = " ".repeat(200);
    const sp = `(${pad}(x)${pad})`;
    check(parenEnd("(a(b)c)d", 0) === 6 && parenEnd(sp + ")", 0) === sp.length - 1 && parenEnd("(a", 0) === -1, "paren_end nesting and window growth");
    check(closeParen("(a; b)", 0) === -1 && closeParen("((a;b))", 0) === 6 && closeParen("(a{)", 0) === -1 && closeParen(sp, 0) === sp.length - 1, "close_paren stops at a statement end outside nested parens");
    const sb = `{${pad}{x}${pad}}`;
    check(braceEnd("{a{b}c}d", 0) === 6 && braceEnd(sb + "}", 0) === sb.length - 1 && braceEnd("{a", 0) === -1, "brace_end nesting and window growth");
    analyzeMem("A24", [
        ["src/dynajs.h", "int JS_ToFloat64(JSContext* ctx, double* pres, JSValueConst val);\n"],
        ["src/modules/z/z-a.c", "static void g(JSContext* ctx, JSValueConst v){\n    double d = 0;\n    JS_ToFloat64 (ctx, &d, v);\n    JS_ToFloat64\n        (ctx, &d, v);\n}\n"],
    ]);
    check(countResults("A24") === 2, `A24 sees a call with space or newline before '(': got ${countResults("A24")}`);
    check(runOne("A16", "src/x.c", "void f(JSContext* ctx){ char* p = js_malloc(ctx, 1); xfree(p); s.free(p); s->free(p); }\n") === 0, "A16 free() only as a bare call");
    check(runOne("A16", "src/x.c", "void f(JSContext* ctx){ char* p = js_malloc(ctx, 1); free ( p ); }\n") === 1, "A16 free() with spaces");
    for (const fn of "localtime gmtime ctime asctime getpwnam getpwuid getgrnam getgrgid gethostbyname gethostbyaddr inet_ntoa ttyname getlogin".split(" ")) {
        check(runOne("A13", "src/x.c", `void f(void){ ${fn}(0); }\n`) === 1, `A13 gate admits ${fn}`);
    }
    check(runOne("A26", "src/x.c", "static int f(rd_t* r){ uint32_t k; src_u32(r, &k); p = malloc(k); return 0; }\n") === 1, "A26 out-parameter reader without an assignment reader");
    check(runOne("C08", "src/modules/z/z.d.ts", "interface A {\n  m: {\n    x: number\n  }\n  n: {\n    x: number\n  }\n}\n") === 0, "C08 ignores members of nested types");
    for (const fn of "inflateInit deflateInit EVP_DigestUpdate SHA256 HMAC PKCS5_x BZ2_x ZSTD_compress LZ4_x BrotliX x_compress x_decompress x_encrypt x_decrypt x_inflate x_deflate".split(" ")) {
        analyzeMem("B02", [["src/modules/z/z-a.c", `static JSValue h(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv){ ${fn}(p, n); return JS_UNDEFINED; }\n`]]);
        check(countResults("B02") === 1, `B02 gate admits ${fn}`);
    }
    for (const tok of "MAX_SAFE_INTEGER 0x7fffffff 0xffffffff 2147483647 4294967295 Number.MAX_VALUE SIZE_MAX INT_MAX".split(" ")) {
        check(r18Col(3, "t.js", `x = ${tok};`), `rule18 limits column admits ${tok}`);
    }
    check(r18Col(3, "t.js", "2 ** 31") && r18Col(3, "t.js", "2**53") && !r18Col(3, "t.js", "2 ** 8 maxsize"), "rule18 limits column powers");
    setOnly("");
    buildActive();
    joinReset();
    resultsReset();

    // Patch selftest
    selftestPatch(dir, check, driverApi());

    // End-to-end selftest
    {
        const tmp = selftestTmp("sweep-e2e");
        file.makeDir(`${tmp}/root/src/modules/z`, { recursive: true });
        file.makeDir(`${tmp}/root/tools`, { recursive: true });
        file.writeFile(`${tmp}/root/src/modules/z/z-a.c`, "void g(size_t k){ void* p = alloca(k); }\n");
        file.writeFile(`${tmp}/root/tools/z.sh`, "#!/bin/bash\necho x\n");
        const e2eRun = (extraArgs) => {
            file.removeAll(`${tmp}/out`);
            const res = sys.exec(dynaBin(), [selfScript(), "--root", `${tmp}/root`, "--out", `${tmp}/out`, ...(extraArgs.includes("--files") ? [] : ["--files", "src/modules/z/z-a.c,tools/z.sh"]), ...extraArgs], {
                stdout: "ignore",
                stderr: "ignore",
                timeoutMs: 30000,
            });
            if (res.code !== 0) return "failed";
            const lines = file.readFile(`${tmp}/out/findings.tsv`).split("\n");
            let out = "";
            for (let i = 1; i < lines.length; i++) if (lines[i]) out += lines[i].split("\t")[0] + " ";
            return out;
        };
        let egot = e2eRun([]);
        check(egot === "A01 F01 ", `end to end: a run with no option checks every rule: ${egot}`);
        egot = e2eRun(["--only", "A01", "--samples", "1"]);
        check(egot === "A01 " && slurpSafe(`${tmp}/out/samples.txt`).text.includes("==== A01 alloca (1 hits, 1 files)\n--- src/modules/z/z-a.c:1"), `end to end: --only with --samples: ${egot}`);
        egot = e2eRun(["--only", ""]);
        check(egot === "", `end to end: an empty --only selects no rule: ${egot}`);
        check(e2eRun(["--only", "nosuchrule"]) === "failed", "end to end: an unknown --only is an error");
        check(e2eRun(["--only", "A01,nosuchrule"]) === "failed", "end to end: one unknown --only entry is an error");
        check(e2eRun(["--root", `${tmp}/nonexistent`]) === "failed", "end to end: a --root with no files is an error");
        egot = e2eRun(["--files", "tools/z.sh"]);
        check(egot === "F01 ", `end to end: --files: ${egot}`);
        file.removeAll(tmp);
    }

    // usedName selftest
    const us = "x function  alpha () {}\n beta: 1\n gamma\n = 2\n deltaX( \n myfunction eps\n function zeta;";
    check(usedName(us, "alpha") && usedName(us, "beta") && usedName(us, "gamma") && usedName(us, "zeta"), "C02 sees function, :, = and ( uses");
    check(!usedName(us, "delta") && !usedName(us, "eps") && !usedName(us, "x"), "C02 needs a whole word followed by a use");

    print(`sweep selftest: ${nline + njoin} rules, ${checks} fixture checks, ${fails} failure(s), ${Math.round(posix.now() - t0)} ms`);
    return fails ? 1 : 0;
}

function driverApi() {
    return {
        JOINS_ALL,
        rules,
        ruleIdx: (id) => ruleById.get(id),
        wantedId,
        setOnly,
        buildActive,
        scanFile,
        runOne,
        walkAll,
        initJoinContext,
        makeKeys,
        die,
        setShardTmp: (t) => { shardTmp = t; },
        spawnSelf,
        startShards,
        finishShardsKeep,
    };
}

export async function sweepMain() {
    const t0 = posix.now();
    let phLast = t0;
    const phases = [];
    const phase = (name) => {
        const t = posix.now();
        phases.push([name, t - phLast]);
        phLast = t;
    };

    const dir = selfDir();
    loadMeta(dir);

    const args = scriptArgs.slice(1);
    if (args[0] === "__lines") {
        setOnly(args[4] || "");
        buildActive();
        return linesWorker(args[1], args[2], args[3]);
    }
    if (args[0] === "__joins") {
        return joinsWorker(args[1], args[2], args[3], args[4] || "");
    }
    if (args[0] === "__analyze") {
        return analyzeWorker(args[1], args[2], args[3], driverApi());
    }

    let oSelftest = false;
    let oUpdate = false;
    const opt = {};
    for (let i = 0; i < args.length; i++) {
        const a = args[i];
        if (a === "--selftest") oSelftest = true;
        else if (a === "--update-baseline") oUpdate = true;
        else if (a === "--only" || a === "--files" || a === "--out" || a === "--root" || a === "--patch" || a === "--since" || a === "--samples") {
            if (i + 1 >= args.length) die(`${a} needs a value`);
            opt[a] = args[++i];
        } else if (a === "-h" || a === "--help") {
            print(usage());
            return 0;
        } else {
            die(`unknown argument ${a}\n${usage()}`);
        }
    }

    const samples = opt["--samples"] && parseInt(opt["--samples"], 10) > 0 ? parseInt(opt["--samples"], 10) : 0;
    if (oSelftest) return await selftest(dir);
    if (!opt["--files"] && !oUpdate) die("sweep: name the files with --files a,b|@list; there is no whole-tree mode (--selftest needs none)");

    if ("--only" in opt) {
        setOnly(opt["--only"]);
        hasOnly = true;
        checkOnly();
    } else {
        setOnly("");
    }
    buildActive();

    let root = opt["--root"] || sys.cwd();
    root = root.replace(/\/$/, "");
    let aw = sys.getEnv("SWEEP_AW") || "";
    if (!aw) {
        if (file.exists(`${root}/.agent-work/merges.tsv`) || file.exists(`${root}/.agent-work/ISSUES.md`)) aw = `${root}/.agent-work`;
        else if (file.exists(`${root}/../merges.tsv`) || file.exists(`${root}/../ISSUES.md`)) aw = root.replace(/\/[^/]+$/, "");
        else aw = `${root}/.agent-work`;
    }

    if ("--patch" in opt) {
        return await patchGuard(opt["--patch"], opt["--since"] || "", root, aw, opt["--out"] || "", driverApi());
    }

    let out = opt["--out"] || sys.getEnv("SWEEP_OUT") || (aw === `${root}/.agent-work` ? `${aw}/sweep` : `${root}/tmp/sweep`);
    if (!out.startsWith("/")) out = `${sys.cwd()}/${out}`;

    const envJobs = sys.getEnv("SWEEP_JOBS");
    const hwThreads = (sys.cpuInfo && sys.cpuInfo().threads) || 4;
    let jobs = Math.min(Math.max(hwThreads, 3), 8);
    if (envJobs !== undefined && envJobs !== "") {
        if (!/^[0-9]+$/.test(envJobs)) die(`SWEEP_JOBS wants a whole number, got ${envJobs}`);
        jobs = Math.min(parseInt(envJobs, 10), Math.max(16, hwThreads * 2));
    }

    const walked = walkAll(root);
    if (!walked.files.length) die(`no files to sweep under ${root}`);
    phase("read");

    const parallel = jobs > 0 && walked.files.length >= 256 && activeRules.length > 0;
    const tmp = `${out}/.shards-${sys.pid()}`;
    if (parallel) {
        shardTmp = tmp;
        file.makeDir(tmp, { recursive: true });
    }
    const splitJoins = parallel && jobs >= 3;
    const nline = splitJoins ? jobs - 1 : jobs;
    const shardProcs = parallel ? startShards(root, walked, nline, opt["--only"] || "", tmp) : null;
    const jw = splitJoins ? startJoinsWorker(root, walked, opt["--only"] || "", tmp) : null;
    const statusP = statusReport(root, aw);

    initJoinContext(root, aw, walked);
    jctx.isWanted = wantedId;
    jctx.emitResult = (id, p, ln, snip, sev) => addResult(ruleById.get(id), p, ln, snip, sev);

    if (parallel) {
        runJoins(splitJoins ? JOINS_MAIN_EARLY : [...JOINS_MAIN_EARLY, ...JOINS_C]);
    } else {
        runJoins([...JOINS_MAIN, ...JOINS_C]);
    }
    metrics();
    const stStart = posix.now();
    const statusLines = await statusP;
    const stMs = posix.now() - stStart;

    let lineData;
    if (splitJoins && parallel) {
        const [, sh] = await Promise.all([finishJoinsWorker(jw), finishShardsKeep(shardProcs, tmp)]);
        file.removeAll(tmp);
        shardTmp = "";
        if (!sh.ok) die("a line shard failed");
        lineData = sh;
    } else if (parallel) {
        const sh = await finishShardsKeep(shardProcs, tmp);
        file.removeAll(tmp);
        shardTmp = "";
        if (!sh.ok) die("a line shard failed");
        lineData = sh;
    } else {
        lineData = runLocal(root, walked);
    }

    if (parallel) {
        const r18Pre = new Map();
        for (const [idx, bits] of lineData.r18Idx) r18Pre.set(walked.files[idx], bits);
        jctx.r18Pre = r18Pre;
        jctx.e03Pre = lineData.e03Pre;
        runJoins(JOINS_MAIN_LATE);
    }

    for (let i = 0; i < walked.files.length; i++) {
        const arr = lineData.lineRes.get(i);
        if (!arr) continue;
        for (let k = 0; k < arr.length; k++) {
            addResult(arr[k].rule, walked.files[i], arr[k].line, arr[k].snip, "");
        }
    }

    phase("rules+joins");
    phases[phases.length - 1][1] -= stMs;

    const full = !hasOnly && !opt["--files"];
    if (opt["--files"]) fileFilter(opt["--files"]);
    sortResults();
    phase("status");
    phases[phases.length - 1][1] += stMs;

    const nd = writeOutputs(out, full, oUpdate, root, t0, phases, statusLines, samples, walked.files.length, lineData.nread, lineData.unitsTotal, walked.skippedBig);
    print(`sweep: ${results.length} findings (${nd} new) in ${Math.round(posix.now() - t0)} ms over ${lineData.nread} files; ${out}/SUMMARY.txt`);
    return 0;
}
