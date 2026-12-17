#!/usr/bin/env dynajs
// Whole-project Clang (-Rpass-missed/analysis=loop-vectorize) and GCC (-fopt-info-vec-missed)
// auto-vectorization opportunity scanner.
// Usage: ./dynajs tools/vec-missed-scan.js [--clang-only|--gcc-only] [--filter <substr>] [--jobs N]

import * as file from "dyna:file";
import * as sys from "dyna:sys";

const args = (sys.args ? sys.args() : (typeof scriptArgs !== "undefined" ? scriptArgs.slice(1) : []));
let runClang = true;
let runGcc = true;
let filterSub = "";
let maxJobs = Math.max(4, Math.min(16, sys.cpus ? sys.cpus() : 8));

for (let i = 0; i < args.length; i++) {
    if (args[i] === "--clang-only") runGcc = false;
    else if (args[i] === "--gcc-only") runClang = false;
    else if (args[i] === "--filter" && i + 1 < args.length) filterSub = args[++i];
    else if (args[i] === "--jobs" && i + 1 < args.length) maxJobs = Math.max(1, parseInt(args[++i], 10) || 8);
}

const dec = new TextDecoder();

function getCompileCommands() {
    const r = sys.Exec("./dynajs", ["tools/cc-lines.js", ".obj/release"], { encoding: "bytes", maxBuffer: 16 << 20 });
    if (r.code !== 0) {
        throw new Error("cc-lines.js failed: " + dec.decode(r.stderr));
    }
    const lines = dec.decode(r.stdout).split("\n").map((l) => l.trim()).filter(Boolean);
    const cmds = [];
    for (const line of lines) {
        const mSrc = line.match(/\s(src\/[^\s]+\.c)(?:\s|$)/);
        if (!mSrc) continue;
        const src = mSrc[1];
        if (filterSub && !src.includes(filterSub)) continue;
        cmds.push({ src, line });
    }
    return cmds;
}

function splitArgs(cmdLine) {
    const out = [];
    let cur = "";
    let q = "";
    for (let i = 0; i < cmdLine.length; i++) {
        const c = cmdLine[i];
        if (q) {
            if (c === q) q = "";
            else cur += c;
        } else if (c === '"' || c === "'") {
            q = c;
        } else if (c === " " || c === "\t") {
            if (cur) { out.push(cur); cur = ""; }
        } else {
            cur += c;
        }
    }
    if (cur) out.push(cur);
    return out;
}

function buildClangArgs(line) {
    const raw = splitArgs(line);
    const cc = raw[0];
    const out = [];
    for (let i = 1; i < raw.length; i++) {
        const a = raw[i];
        if (a === "-o" || a === "-MF" || a === "-MT") { i++; continue; }
        if (a === "-MMD" || a === "-MP" || a === "-MD" || a === "-Werror" || a.startsWith("-Werror=")) continue;
        out.push(a);
    }
    out.push("-Rpass=loop-vectorize", "-Rpass-missed=loop-vectorize", "-Rpass-analysis=loop-vectorize", "-o", "/dev/null");
    return { cc, args: out };
}

function getGccBin() {
    const r = sys.Exec("sh", ["tools/cc-gcc.sh"], { encoding: "bytes" });
    if (r.code !== 0) return null;
    return dec.decode(r.stdout).trim() || null;
}

function buildGccArgs(gccBin, line) {
    const raw = splitArgs(line);
    const out = [];
    for (let i = 1; i < raw.length; i++) {
        const a = raw[i];
        if (a === "-o" || a === "-MF" || a === "-MT") { i++; continue; }
        if (a === "-MMD" || a === "-MP" || a === "-MD" || a === "-Werror" || a.startsWith("-Werror=")) continue;
        if (a === "-ftrivial-auto-var-init=zero" || a.startsWith("-W") || a.startsWith("-Qunused") || a.startsWith("-flto")) continue;
        if (a === "-arch") { i++; continue; }
        out.push(a);
    }
    out.push("-fopt-info-vec-optimized", "-fopt-info-vec-missed", "-o", "/dev/null");
    return { cc: gccBin, args: out };
}

async function runPool(items, concurrency, worker) {
    let idx = 0;
    const workers = [];
    for (let w = 0; w < concurrency; w++) {
        workers.push((async () => {
            while (idx < items.length) {
                const i = idx++;
                await worker(items[i], i);
            }
        })());
    }
    await Promise.all(workers);
}

function execAsync(cc, argv) {
    return new Promise((resolve) => {
        const proc = new sys.Spawn(cc, argv, { stdout: "ignore", stderr: "pipe" });
        const chunks = [];
        const reader = proc.stderr.getReader();
        (async () => {
            try {
                while (true) {
                    const { value, done } = await reader.read();
                    if (done) break;
                    chunks.push(value);
                }
            } catch (_) {}
            const st = await proc.wait();
            let total = 0;
            for (const c of chunks) total += c.length;
            const buf = new Uint8Array(total);
            let off = 0;
            for (const c of chunks) { buf.set(c, off); off += c.length; }
            resolve({ code: st.code, stderr: dec.decode(buf) });
        })();
    });
}

function classifyReason(msg) {
    const m = msg.toLowerCase();
    if (m.includes("unsafe dependent memory") || m.includes("cannot prove it is safe to reorder") || m.includes("data dep") || m.includes("alias")) return "aliasing/dependence";
    if (m.includes("call instruction cannot be vectorized") || m.includes("not vectorized: statement") || m.includes("function call")) return "call-in-loop";
    if (m.includes("could not determine number of loop iterations") || m.includes("not a countable loop") || m.includes("number of iterations")) return "uncountable-bound";
    if (m.includes("control flow") || m.includes("switch") || m.includes("early exit") || m.includes("multiple exits")) return "control-flow/branch";
    if (m.includes("reduction") || m.includes("floating-point") || m.includes("fast-math") || m.includes("cannot be reordered")) return "fp-reduction/order";
    if (m.includes("cost") || m.includes("not beneficial") || m.includes("not profitable")) return "cost-model";
    if (m.includes("mixed data types") || m.includes("type conversion") || m.includes("unsupported")) return "type/op-unsupported";
    return "other";
}

function summarize(label, vectorizedMap, missedMap) {
    const byCat = new Map();
    const byFile = new Map();
    for (const [key, entry] of missedMap) {
        byCat.set(entry.cat, (byCat.get(entry.cat) || 0) + 1);
        const f = byFile.get(entry.file) || { total: 0, actionable: 0 };
        f.total++;
        if (entry.cat === "aliasing/dependence" || entry.cat === "fp-reduction/order" || entry.cat === "call-in-loop" || entry.cat === "control-flow/branch") {
            f.actionable++;
        }
        byFile.set(entry.file, f);
    }
    console.log(`\n=== ${label} AUTO-VECTORIZATION SUMMARY ===`);
    console.log(`Vectorized loops: ${vectorizedMap.size} | Missed loops (unique file:line): ${missedMap.size}`);
    console.log("By category:");
    for (const [cat, cnt] of [...byCat.entries()].sort((a, b) => b[1] - a[1])) {
        console.log(`  ${String(cnt).padStart(5)}  ${cat}`);
    }
    console.log("Top 25 files by actionable missed loops (aliasing/dependence, fp-reduction, call-in-loop, control-flow):");
    const topFiles = [...byFile.entries()].sort((a, b) => b[1].actionable - a[1].actionable || b[1].total - a[1].total).slice(0, 25);
    for (const [f, st] of topFiles) {
        console.log(`  ${String(st.actionable).padStart(4)} actionable (${String(st.total).padStart(4)} total)  ${f}`);
    }
}

function writeTsv(pathStr, missedMap) {
    const rows = ["file\tline\tcategory\treason"];
    const sorted = [...missedMap.values()].sort((a, b) => a.file.localeCompare(b.file) || a.line - b.line);
    for (const e of sorted) {
        rows.push(`${e.file}\t${e.line}\t${e.cat}\t${e.reason.replace(/[\t\r\n]+/g, " ")}`);
    }
    file.writeFile(new file.Path(pathStr), rows.join("\n") + "\n");
}

const cmds = getCompileCommands();
file.makeDir(new file.Path(".agent-work/vec-audit"), { recursive: true });
console.log(`vec-missed-scan: scanning ${cmds.length} translation units (jobs=${maxJobs})...`);

if (runClang) {
    const t0 = Date.now();
    const vecMap = new Map();
    const missMap = new Map();
    await runPool(cmds, maxJobs, async (item) => {
        const { cc, args: argv } = buildClangArgs(item.line);
        const res = await execAsync(cc, argv);
        for (const l of res.stderr.split("\n")) {
            const m = l.match(/^(src\/[^:]+):(\d+):\d+:\s+remark:\s+(.*)$/);
            if (!m) continue;
            const [, f, lnStr, msg] = m;
            const ln = parseInt(lnStr, 10);
            const key = `${f}:${ln}`;
            if (msg.includes("vectorized loop")) {
                vecMap.set(key, msg);
            } else if (msg.includes("loop not vectorized")) {
                const prev = missMap.get(key);
                const isAnalysis = msg.includes("[-Rpass-analysis=loop-vectorize]");
                if (!prev || isAnalysis) {
                    const clean = msg.replace(/\s*\[-Rpass[^\]]*\]\s*$/, "");
                    missMap.set(key, { file: f, line: ln, reason: clean, cat: classifyReason(clean) });
                }
            }
        }
    });
    console.log(`Clang scan done in ${((Date.now() - t0) / 1000).toFixed(1)}s`);
    summarize("CLANG", vecMap, missMap);
    writeTsv(".agent-work/vec-audit/clang-missed.tsv", missMap);
}

if (runGcc) {
    const gccBin = getGccBin();
    if (!gccBin) {
        console.log("GCC not found via tools/cc-gcc.sh; skipping GCC scan.");
    } else {
        const t0 = Date.now();
        const vecMap = new Map();
        const missMap = new Map();
        await runPool(cmds, maxJobs, async (item) => {
            const { cc, args: argv } = buildGccArgs(gccBin, item.line);
            const res = await execAsync(cc, argv);
            for (const l of res.stderr.split("\n")) {
                const m = l.match(/^(src\/[^:]+):(\d+):\d+:\s+(optimized|missed):\s+(.*)$/);
                if (!m) continue;
                const [, f, lnStr, kind, msg] = m;
                const ln = parseInt(lnStr, 10);
                const key = `${f}:${ln}`;
                if (kind === "optimized") {
                    vecMap.set(key, msg);
                } else if (kind === "missed" && (msg.includes("couldn't vectorize loop") || msg.includes("not vectorized:"))) {
                    const prev = missMap.get(key);
                    if (!prev || msg.includes("not vectorized:")) {
                        missMap.set(key, { file: f, line: ln, reason: msg, cat: classifyReason(msg) });
                    }
                }
            }
        });
        console.log(`GCC (${gccBin}) scan done in ${((Date.now() - t0) / 1000).toFixed(1)}s`);
        summarize("GCC", vecMap, missMap);
        writeTsv(".agent-work/vec-audit/gcc-missed.tsv", missMap);
    }
}
