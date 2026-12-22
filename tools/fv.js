// tools/fv.js [--only a,b] [--mutants] [--cbmc|--tla|--bounded|--rocq] [--deep --strict --tool cbmc|esbmc --define A=1 --timeout S] [--fetch] [--jobs N] [--list]:
// formal verification, timed: CBMC proofs and TLC models of tests/fv, and bounded CBMC+ESBMC harnesses of tests/fv/bounded (header lines "// formal: key=value"; verdicts PROVED, CEX, UNWIND, TIMEOUT, ERROR).
// --mutants runs faulted copies that must be refuted (CBMC proofs, TLA, bounded mutants.tsv); exit 1 on any unexpected result. A harness marked deep=1 runs only with --deep or --only; --strict also fails UNWIND and TIMEOUT.
// --rocq: tests/fv/rocq compiled under .obj/fv/rocq; no Admitted/admit/Axiom/Parameter (ROCQ_ALLOW), every theorem's Print Assumptions closed, rocqchk without axioms,
// then diff.c (the real C) against the model extracted to OCaml, on sampled inputs only. SKIP with the reason when rocq, ocamlopt or cc is missing.
import * as sys from "dyna:sys";
import * as file from "dyna:file";
import { Command } from "dyna:args";
import { monotonicNano } from "dyna:time";
import { PROOFS, MUTANTS, TLA, TLA_MUTANTS, ROCQ_MUTANTS } from "../tests/fv/proofs.js";

const { Path } = file;
const SELF_PATH = new Path(scriptArgs[0]);
const ROOT = (SELF_PATH.isAbsolute ? SELF_PATH : Path.cwd().join(scriptArgs[0])).toString().replace(/\/tools\/fv\.js$/, "");
sys.chDir(ROOT);
const OBJ = ".obj/fv", LOGS = `${OBJ}/logs`, MUT = `${OBJ}/mut`;
file.makeDir(new Path(LOGS), { recursive: true });
const DYNA_LOG = sys.getEnv("DYNA_LOG") || ".agent-work/test.log";
const pad = (n, w = 2) => String(n).padStart(w, "0");
const stamp = () => { const d = new Date(); return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())} ${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}.${pad(d.getMilliseconds(), 3)}`; };
const dlog = (...f) => { try { file.writeFile(DYNA_LOG, `${stamp()}\tfv\t` + f.join("\t") + "\n", { append: true }); } catch (e) { } };
const secsSince = (t) => Number(monotonicNano() - t) / 1e9;

async function drain(pipe) {
    const parts = [];
    for await (const c of pipe) parts.push(c);
    const all = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
    parts.reduce((o, p) => (all.set(p, o), o + p.length), 0);
    return new TextDecoder().decode(all);
}
async function sh(argv, timeoutMs, extra = {}) {
    const p = new sys.Spawn(argv[0], argv.slice(1), { stdin: "ignore", ...(timeoutMs ? { timeoutMs } : {}), ...extra });
    const [out, err] = await Promise.all([drain(p.stdout), drain(p.stderr)]);
    const r = await p.wait();
    p.close();
    return { code: r.code ?? -1, timedOut: !!r.timedOut, all: out + err, out };
}
const readOrNull = (p) => { try { return file.readFile(p); } catch (e) { return null; } };

const BDIR = "tests/fv/bounded";
const BINC = ["-Isrc", "-Isrc/core", "-Isrc/modules/asn1", `-I${BDIR}`];
function bHeader(path, defOpt) {
    const h = { unwind: "8", srcs: [], defines: [], cbmc: [], esbmc: [], timeout: 300, tools: ["cbmc", "esbmc"] };
    for (const line of (readOrNull(path) ?? "").split("\n")) {
        const m = line.match(/^\/\/ formal: ([a-z-]+)=(.*)$/);
        if (!m) continue;
        const [, k, v] = m, words = v.trim().split(/\s+/).filter(Boolean);
        if (k === "unwind") h.unwind = v.trim();
        else if (k === "esbmc-unwind") h.eunwind = v.trim();
        else if (k === "src") h.srcs = words;
        else if (k === "define") h.defines = words;
        else if (k === "cbmc") h.cbmc = words;
        else if (k === "esbmc") h.esbmc = words;
        else if (k === "tools") h.tools = words;
        else if (k === "timeout") h.timeout = Number(v);
        else if (k === "deep") h.deep = v.trim() === "1";
    }
    const over = new Map(defOpt.map((d) => [d.split("=")[0], d]));
    h.defines = [...h.defines.filter((d) => !over.has(d.split("=")[0])), ...over.values()];
    return h;
}
function bNames() {
    try { return file.readDir(BDIR).map((e) => e.name).filter((n) => n.endsWith(".c")).map((n) => n.slice(0, -2)).sort(); } catch (e) { return []; }
}
function bOverlay(label, edit) {
    const dir = `${MUT}/${label}`;
    file.removeAll(new Path(dir));
    const src = readOrNull(edit.file);
    if (src === null) throw new Error(`cannot read ${edit.file}`);
    if (src.split(edit.old).length - 1 !== 1) throw new Error(`edit text matches ${src.split(edit.old).length - 1} times in ${edit.file}`);
    const dst = `${dir}/${edit.file.replace(/^src\//, "")}`;
    file.makeDir(new Path(dst.replace(/\/[^/]+$/, "")), { recursive: true });
    file.writeFile(dst, src.replace(edit.old, () => edit.new));
    return { dir, from: edit.file, to: dst };
}
function bArgv(tool, name, h, ov) {
    const srcs = h.srcs.map((s) => (ov && ov.from === s ? ov.to : s));
    const incs = [...(ov ? [`-I${ov.dir}`] : []), ...BINC, ...(ov ? [`-I${ov.from.replace(/\/[^/]+$/, "")}`] : [])];
    const hs = `${BDIR}/${name}.c`;
    if (tool === "cbmc") {
        return ["cbmc", hs, ...srcs, ...incs, "-DFV_CBMC", ...h.defines.map((d) => `-D${d}`), "--unwind", h.unwind, "--unwinding-assertions",
            "--bounds-check", "--pointer-check", "--signed-overflow-check", "--unsigned-overflow-check", "--conversion-check", "--undefined-shift-check",
            "--div-by-zero-check", "--sat-solver", "cadical", "--drop-unused-functions", "--object-bits", "10", ...h.cbmc];
    }
    return ["esbmc", hs, ...srcs, ...incs, "-DFV_ESBMC", ...h.defines.map((d) => `-D${d}`), "--unwind", h.eunwind || h.unwind, "--memory-leak-check", "--overflow-check", ...h.esbmc];
}
function bVerdict(tool, r) {
    if (r.timedOut) return { v: "TIMEOUT", note: "" };
    if (/^VERIFICATION SUCCESSFUL/m.test(r.all)) return { v: "PROVED", note: "" };
    if (/^VERIFICATION FAILED/m.test(r.all)) {
        if (tool === "cbmc") {
            const fails = [...r.all.matchAll(/^\[([^\]]+)\] (.*): FAILURE$/gm)].map((m) => ({ id: m[1], text: m[2] }));
            const real = fails.filter((f) => !f.id.includes(".unwind."));
            if (real.length) return { v: "CEX", note: `${real.length} failed: ${real[0].id}: ${real[0].text}`.slice(0, 150) };
            return { v: "UNWIND", note: "unwinding assertion only" };
        }
        const m = r.all.match(/Violated property:\n\s*(.*)\n\s*(.*)/);
        if (/unwinding assertion/i.test(r.all.match(/Violated property:[\s\S]{0,300}/)?.[0] ?? "")) return { v: "UNWIND", note: "unwinding assertion only" };
        return { v: "CEX", note: (m ? `${m[1].trim()}: ${m[2].trim()}` : "").slice(0, 150) };
    }
    return { v: "ERROR", note: (r.all.split("\n").filter((l) => /error|ERROR|too many|unsupported/i.test(l))[0] ?? `rc=${r.code}`).slice(0, 150) };
}
async function bRun(name, tool, label, ov, defOpt, timeoutOpt) {
    const h = bHeader(`${BDIR}/${name}.c`, defOpt);
    const argv = bArgv(tool, name, h, ov);
    const t = monotonicNano();
    dlog("START", `${label}.${tool}`);
    const r = await sh(argv, (timeoutOpt || h.timeout) * 1000);
    const secs = secsSince(t);
    const v = bVerdict(tool, r);
    file.writeFile(new Path(`${LOGS}/${label}.${tool}.log`), `== ${stamp()} START ${label} ${tool}\n${argv.join(" ")}\n${r.all}\n== ${stamp()} END ${label} ${tool} ${v.v} ${secs.toFixed(1)}s\n`);
    dlog("END", `${label}.${tool}`, v.v, secs.toFixed(1) + "s");
    return { ...v, secs };
}

const CBMC_FLAGS = ["--bounds-check", "--pointer-check", "--signed-overflow-check", "--undefined-shift-check", "--div-by-zero-check", "--unwinding-assertions", "--drop-unused-functions", "--no-malloc-may-fail", "--sat-solver", "cadical"];
const CBMC_TIMEOUT_MS = Number(sys.getEnv("FV_TIMEOUT_S") || 300) * 1000;

function overlay(id, edits) {
    const dir = `${MUT}/${id}`;
    file.removeAll(new Path(dir));
    const map = new Map();
    for (const e of edits) {
        const src = readOrNull(e.file);
        if (src === null) throw new Error(`mutant ${id}: cannot read ${e.file}`);
        const cur = map.get(e.file) ?? src;
        const n = cur.split(e.old).length - 1;
        if (n !== 1) throw new Error(`mutant ${id}: edit text matches ${n} times in ${e.file}`);
        map.set(e.file, cur.replace(e.old, () => e.new));
    }
    const out = new Map();
    for (const [f, text] of map) {
        const rel = f.replace(/^src\//, "");
        const dst = `${dir}/${rel}`;
        file.makeDir(new Path(dst.replace(/\/[^/]+$/, "")), { recursive: true });
        file.writeFile(dst, text);
        out.set(f, dst);
    }
    return { dir, files: out };
}

async function runCbmc(proof, mutEdits, label) {
    const edits = [...(proof.patch ?? []), ...mutEdits];
    const ov = edits.length ? overlay(label, edits) : null;
    const srcs = proof.srcs.map((s) => ov?.files.get(s) ?? s);
    const incs = [...(ov ? [`-I${ov.dir}`] : []), "-Itests/fv", "-Isrc", "-Isrc/core", "-Isrc/modules/imap", "-I."];
    if (ov) for (const f of ov.files.keys()) incs.push(`-I${f.replace(/\/[^/]+$/, "")}`);
    const defs = proof.define.map((d) => `-D${d}`);
    const argv = ["cbmc", proof.harness, ...srcs, ...incs, ...defs, "--function", proof.fn, "--unwind", String(proof.unwind), "--object-bits", String(proof.ob ?? 10), ...(proof.unwindset ? ["--unwindset", proof.unwindset] : []), ...CBMC_FLAGS];
    const t = monotonicNano();
    dlog("START", label);
    const r = await sh(argv, CBMC_TIMEOUT_MS);
    const secs = secsSince(t);
    const fails = [...r.all.matchAll(/^\[([^\]]+)\] (.*): FAILURE$/gm)].map((m) => ({ id: m[1], text: m[2] }));
    let status, note = "";
    if (r.timedOut) { status = "ERROR"; note = "timeout"; }
    else if (/^VERIFICATION SUCCESSFUL/m.test(r.all)) status = "PASS";
    else if (/^VERIFICATION FAILED/m.test(r.all)) {
        const real = fails.filter((f) => !f.id.includes(".unwind."));
        if (real.length) { status = "FAIL"; note = `${real.length} failed: ${real[0].id}: ${real[0].text}`; }
        else { status = "ERROR"; note = "unwinding assertion only"; }
    } else { status = "ERROR"; note = (r.all.split("\n").filter((l) => /error|ERROR|too many/.test(l))[0] ?? `rc=${r.code}`).slice(0, 160); }
    file.writeFile(new Path(`${LOGS}/${label}.log`), `== ${new Date().toISOString()} START ${label}\n${argv.join(" ")}\n${r.all}\n== ${new Date().toISOString()} END ${label} ${status} ${secs.toFixed(1)}s\n`);
    dlog("END", label, status, secs.toFixed(1) + "s");
    return { status, note, secs };
}

const PIN = Object.fromEntries((readOrNull("tests/fv/tla2tools.pin") ?? "").split("\n").filter(Boolean).map((l) => l.split("\t")));
const JAR = `${OBJ}/tla2tools.jar`;
const JAVA = ["/opt/homebrew/opt/openjdk/bin/java", sys.getEnv("JAVA_HOME") ? `${sys.getEnv("JAVA_HOME")}/bin/java` : "", "java"].find((j) => j === "java" || (j && file.exists(j)));

async function sha256(p) { return (await sh(["shasum", "-a", "256", p])).all.split(/\s/)[0]; }
async function jarOk() { return file.exists(JAR) && (await sha256(JAR)) === PIN.sha256; }
async function fetchJar() {
    file.makeDir(new Path(OBJ), { recursive: true });
    const r = await sh(["curl", "-sSL", "--fail", "-o", `${JAR}.part`, PIN.url], 120000);
    if (r.code !== 0) throw new Error(`download failed: ${r.all}`);
    const got = await sha256(`${JAR}.part`);
    if (got !== PIN.sha256) { file.remove(`${JAR}.part`); throw new Error(`sha256 mismatch: want ${PIN.sha256} got ${got}`); }
    await sh(["mv", `${JAR}.part`, JAR]);
}

async function runTla(spec, specFile, cfgFile, label) {
    const meta = `${OBJ}/meta/${label}`;
    file.removeAll(new Path(meta));
    file.makeDir(new Path(meta), { recursive: true });
    const argv = [JAVA, "-XX:+UseParallelGC", "-cp", JAR, "tlc2.TLC", "-config", cfgFile, "-metadir", meta, "-workers", "4", "-nowarning", specFile];
    const t = monotonicNano();
    dlog("START", label);
    const r = await sh(argv, 600000);
    const secs = secsSince(t);
    let status, note = "";
    const states = ([...r.all.matchAll(/(\d+) distinct states found/g)].pop() ?? [])[1] ?? "?";
    if (r.timedOut) { status = "ERROR"; note = "timeout"; }
    else if (/Model checking completed\. No error has been found\./.test(r.all)) { status = "PASS"; note = `${states} distinct states`; }
    else if (/Deadlock reached|Invariant .* is violated|Temporal properties were violated|Action property .* is violated/.test(r.all) && !/unexpected exception/.test(r.all)) {
        status = "FAIL"; note = (r.all.match(/Error: (Deadlock reached|Invariant \S+ is violated|Temporal properties were violated|Action property \S+ is violated)/) ?? [])[1] ?? "violation";
    } else { status = "ERROR"; note = (r.all.split("\n").filter((l) => /rror/.test(l))[0] ?? `rc=${r.code}`).slice(0, 160); }
    file.writeFile(new Path(`${LOGS}/${label}.log`), `== ${new Date().toISOString()} START ${label}\n${argv.join(" ")}\n${r.all}\n== ${new Date().toISOString()} END ${label} ${status} ${secs.toFixed(1)}s rc=${r.code}\n`);
    dlog("END", label, status, secs.toFixed(1) + "s");
    return { status, note, secs };
}

const RDIR = "tests/fv/rocq";
// "File.v:word" entries that may stay; empty, and it should stay empty.
const ROCQ_ALLOW = [];
const ROCQ_BANNED = /\b(?:Admitted|admit|Admit|give_up|Axiom|Axioms|Parameter|Parameters|Conjecture|Conjectures|bypass_check)\b|\bUnset\s+(?:Guard|Positivity|Universe)\s+Checking\b|\b(?:Extract\s+(?:Constant|Inductive|Inlined)|Declare\s+ML)\b/g;
const ROCQ_STATED = /^(?:#\[[^\]]*\]\s*)?(?:(?:Local|Global|Program|Polymorphic)\s+)*(Theorem|Lemma|Corollary|Proposition|Fact|Remark)\s+([A-Za-z_][\w']*)/;
const ROCQ_TIMEOUT_MS = Number(sys.getEnv("FV_TIMEOUT_S") || 600) * 1000;

// Blanks comments (they nest) and strings, keeping line numbers.
function rStrip(src) {
    let out = "", depth = 0, str = false;
    for (let i = 0; i < src.length; i++) {
        const c = src[i], two = c + (src[i + 1] ?? "");
        if (str) { str = c !== '"'; out += c === "\n" ? c : " "; continue; }
        if (!depth && c === '"') { str = true; out += " "; continue; }
        if (two === "(*") { depth++; out += "  "; i++; continue; }
        if (depth && two === "*)") { depth--; out += "  "; i++; continue; }
        out += depth && c !== "\n" ? " " : c;
    }
    return out;
}
// Forbidden words, assumptions declared outside a Section, the stated theorems and the FV imports of one file.
function rScan(name, src) {
    const code = rStrip(src), bad = [], stated = [], deps = [], open = [];
    for (const m of code.matchAll(ROCQ_BANNED)) {
        if (!ROCQ_ALLOW.includes(`${name}:${m[0]}`)) bad.push(`${name}:${code.slice(0, m.index).split("\n").length}: ${m[0]}`);
    }
    for (const sentence of code.split(/\.(?=\s|$)/).map((s) => s.trim())) {
        let m;
        if ((m = sentence.match(/^(Section|Module)\b(?![\s\S]*:=)/))) open.push(m[1]);
        else if (/^End\b/.test(sentence)) open.pop();
        else if ((m = sentence.match(/^(?:(?:Local|Global)\s+)?(Variables?|Hypothes[ie]s|Context)\b/)) && !open.includes("Section")) bad.push(`${name}: ${m[1]} outside a Section`);
        else if ((m = sentence.match(ROCQ_STATED))) stated.push({ kind: m[1], name: m[2] });
        else if ((m = sentence.match(/^From\s+FV\s+Require(?:\s+(?:Import|Export))?\s+([\s\S]+)$/))) deps.push(...m[1].split(/\s+/));
    }
    return { bad, stated, deps };
}
async function rTools() {
    const probe = async (argv) => { try { return (await sh(argv, 60000)).code === 0; } catch (e) { return false; } };
    if (!await probe(["rocq", "--version"])) return { skip: "rocq not found (brew install rocq)" };
    let ocaml = null;
    if (await probe(["ocamlfind", "ocamlopt", "-version"])) ocaml = ["ocamlfind", "ocamlopt"];
    else if (await probe(["ocamlopt", "-version"])) ocaml = ["ocamlopt"];
    else return { skip: "ocaml (ocamlopt) not found" };
    const cc = sys.getEnv("CC") || "cc";
    if (!await probe([cc, "--version"])) return { skip: `C compiler ${cc} not found` };
    const chk = await probe(["rocqchk", "-v"]) ? "rocqchk" : (await probe(["coqchk", "-v"]) ? "coqchk" : null);
    return { ocaml, cc, chk };
}
const rLog = (label, stage, argv, r) => file.writeFile(new Path(`${LOGS}/rocq-${label}.log`), `== ${stamp()} ${stage} rc=${r.code}\n${argv.join(" ")}\n${r.all}\n`, { append: true });
const rFirst = (text) => (text.split("\n").filter((l) => /^Error|rror:|^File |MISMATCH|INCOMPLETE/.test(l)).slice(0, 3).join(" | ") || text.slice(-200).replace(/\n/g, " ")).slice(0, 220);

// Copies the .v files (with a mutant's edit) to .obj/fv/rocq/label, scans and compiles them there.
async function rBuild(label, edit, only) {
    const work = `${OBJ}/rocq/${label}`;
    file.removeAll(new Path(work));
    file.makeDir(new Path(work), { recursive: true });
    file.writeFile(new Path(`${LOGS}/rocq-${label}.log`), "");
    const names = file.readDir(RDIR).map((e) => e.name).filter((n) => n.endsWith(".v")).sort();
    const files = new Map(), bad = [];
    for (const n of names) {
        let src = file.readFile(`${RDIR}/${n}`);
        if (edit && edit.file === n) {
            if (edit.append !== undefined) src += edit.append;
            else if (src.split(edit.old).length !== 2) return { status: "ERROR", at: "edit", note: `edit text does not match exactly once in ${n}` };
            else src = src.replace(edit.old, () => edit.new);
        }
        file.writeFile(`${work}/${n}`, src);
        const scan = rScan(n, src);
        bad.push(...scan.bad);
        files.set(n.slice(0, -2), scan);
    }
    if (bad.length) return { status: "FAIL", at: "scan", note: `forbidden: ${bad.slice(0, 4).join("; ")}` };
    for (const [mod, scan] of files) {
        if (!mod.endsWith("Model")) continue;
        const proofs = files.get(mod.replace(/Model$/, "Proofs"));
        if (!proofs?.stated.some((t) => t.kind === "Theorem")) return { status: "FAIL", at: "scan", note: `${mod}.v has no ${mod.replace(/Model$/, "Proofs")}.v with a Theorem` };
    }
    const order = [], seen = new Set();
    const visit = (m) => { if (seen.has(m) || !files.has(m)) return; seen.add(m); files.get(m).deps.forEach(visit); order.push(m); };
    [...files.keys()].filter((m) => !only || only.includes(m)).forEach(visit);
    for (const m of order) {
        const argv = ["rocq", "c", "-q", "-w", "-extraction-default-directory", "-Q", ".", "FV", `${m}.v`];
        const r = await sh(argv, ROCQ_TIMEOUT_MS, { cwd: work });
        rLog(label, `compile ${m}.v`, argv, r);
        if (r.code !== 0) return { status: "FAIL", at: `compile:${m}.v`, note: r.timedOut ? "timeout" : rFirst(r.all) };
    }
    const theorems = order.flatMap((m) => files.get(m).stated.map((t) => `${m}.${t.name}`));
    return { status: "PASS", at: "compile", work, order, theorems, note: `${order.length} files` };
}
// Print Assumptions for every stated theorem, generated here so none can be left out.
async function rAudit(label, b) {
    if (!b.theorems.length) return { status: "FAIL", at: "audit", note: "no theorem found" };
    const mods = [...new Set(b.theorems.map((t) => t.split(".")[0]))];
    const text = mods.map((m) => `From FV Require ${m}.\n`).join("") + b.theorems.map((t) => `Goal True. idtac "@@ ${t}". Abort.\nPrint Assumptions FV.${t}.\n`).join("");
    file.writeFile(`${b.work}/Audit.v`, text);
    const argv = ["rocq", "c", "-q", "-Q", ".", "FV", "Audit.v"];
    const r = await sh(argv, ROCQ_TIMEOUT_MS, { cwd: b.work });
    rLog(label, "audit", argv, r);
    if (r.code !== 0) return { status: "FAIL", at: "audit", note: rFirst(r.all) };
    const got = new Map(r.out.split(/^@@ /m).slice(1).map((s) => [s.split("\n")[0].trim(), s.slice(s.indexOf("\n") + 1).trim()]));
    const open = b.theorems.filter((t) => got.get(t) !== "Closed under the global context");
    if (open.length) return { status: "FAIL", at: "audit", note: `not closed: ${open[0]}: ${(got.get(open[0]) ?? "no output").replace(/\s+/g, " ")}`.slice(0, 200) };
    return { status: "PASS", at: "audit", note: `${b.theorems.length} theorems closed under the global context` };
}
// The independent checker re-checks the compiled proofs and lists what they rest on.
async function rCheck(label, b, chk) {
    const argv = [chk, "-silent", "-o", "-Q", ".", "FV", ...b.order.map((m) => `FV.${m}`)];
    const r = await sh(argv, ROCQ_TIMEOUT_MS, { cwd: b.work });
    rLog(label, "rocqchk", argv, r);
    const clean = ["Axioms", "type-in-type", "unsafe (co)fixpoints", "positivity is assumed"].filter((k) => !r.all.includes(`${k}: <none>`));
    if (r.code !== 0 || clean.length) return { status: "FAIL", at: "chk", note: r.code ? rFirst(r.all) : `not <none>: ${clean.join(", ")}` };
    return { status: "PASS", at: "chk", note: "no axioms, no unsafe features" };
}
async function rDriver(label, b, tools) {
    file.writeFile(`${b.work}/driver.ml`, file.readFile(`${RDIR}/driver.ml`));
    const argv = [...tools.ocaml, "-o", "driver", "model.mli", "model.ml", "driver.ml"];
    const r = await sh(argv, ROCQ_TIMEOUT_MS, { cwd: b.work });
    rLog(label, "ocamlopt", argv, r);
    return r.code === 0 ? null : { status: "ERROR", at: "driver", note: rFirst(r.all) };
}
// Compiles diff.c against the real sources (or a mutant overlay) and checks its vectors with the extracted model.
async function rDiff(label, ref, tools, mut, seed) {
    const dir = `${OBJ}/rocq/${label}`;
    file.makeDir(new Path(dir), { recursive: true });
    const ov = mut ? overlay(`rocq-${label}`, [mut]) : null;
    const srcs = ["src/core/smppk/smppk-win.c", "src/core/jobqk/jobqk-store.c",
        "src/core/cronk/cronk-next.c", "src/core/cronk/cronk-parse.c", "src/core/cronk/cronk-tz.c",
        "src/core/mysqlk/mysqlk-wire.c",
        "src/core/grpck/grpck-wire.c", "src/core/grpck/grpck-h2.c", "src/core/grpck/grpck-hpack.c",
        "src/core/arrowk/arrowk-table.c", "src/core/parquetk/parquetk-thrift.c",
        "src/core/mqttk/mqttk-wire.c", "src/core/natsk/natsk-wire.c",
        "src/core/otelk/otelk-wire.c", "src/dyna-io.c", "src/core/dyn-prng.c",
        "src/core/dyn-codec.c", "src/core/dyn-compress.c", "src/core/dyn-hash.c",
        "src/core/dyn-par.c", "src/core/dyn-pool.c",
        "src/core/simdk/simdk-core.c", "src/core/simdk/simdk-scalar.c",
        "src/core/simdk/simdk-neon.c", "src/core/simdk/simdk-i8.c",
        "src/core/simdk/simdk-sse42.c", "src/core/simdk/simdk-avx2.c",
        "src/core/simdk/simdk-avx512.c", "src/core/simdk/simdk-sve.c",
        "src/core/simdk/simdk-ai.c"];
    const sqp = await sh(["pkg-config", "--cflags", "--libs", "sqlite3"], 10000);
    const sqFlags = sqp.code === 0 ? String(sqp.out ?? sqp.all ?? "").trim().split(/\s+/).filter(Boolean) : ["-lsqlite3"];
    const incs = [...(ov ? [`-I${ov.dir}`, `-I${ov.dir}/core`] : []), "-Isrc", "-Isrc/core", "-Itests", ...srcs.filter((s) => ov?.files.has(s)).map((s) => `-I${s.replace(/\/[^/]+$/, "")}`)];
    const cc = [tools.cc, "-std=c17", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-DCONFIG_SQLITE",
        ...incs, "-o", `${dir}/diff`, "tests/fv/rocq/diff.c", ...srcs.map((s) => ov?.files.get(s) ?? s), ...sqFlags, "-lm", "-lpthread"];
    let r = await sh(cc, ROCQ_TIMEOUT_MS);
    rLog(label, "cc", cc, r);
    if (r.code !== 0) return { status: "ERROR", at: "cc", note: rFirst(r.all) };
    const vec = `${dir}/vectors.txt`, run = [`${dir}/diff`, vec];
    r = await sh(run, ROCQ_TIMEOUT_MS, seed === undefined ? {} : { env: { DYN_FUZZ_SEED: String(seed) }, extendEnv: true });
    rLog(label, "diff", run, r);
    if (r.code !== 0) return { status: "ERROR", at: "run", note: rFirst(r.all) };
    const sd = (r.all.match(/seed (\d+)/) ?? [])[1];
    const drv = [`${ref.work}/driver`, vec];
    r = await sh(drv, ROCQ_TIMEOUT_MS);
    rLog(label, "driver", drv, r);
    file.remove(vec);
    const sum = (r.all.match(/differential: .*/) ?? ["no summary"])[0];
    if (r.code === 0) return { status: "PASS", at: "diff", note: `${sum}, seed ${sd}` };
    if (r.code === 1) return { status: "MISMATCH", at: "diff", note: `${sum}; ${rFirst(r.all)}`.slice(0, 220) };
    return { status: "ERROR", at: "diff", note: rFirst(r.all) };
}
async function rTimed(label, fn) {
    const t = monotonicNano();
    dlog("START", `rocq.${label}`);
    let r;
    try { r = await fn(); } catch (e) { r = { status: "ERROR", at: "lane", note: e.message }; }
    r.secs = secsSince(t);
    dlog("END", `rocq.${label}`, r.status, r.secs.toFixed(1) + "s");
    return r;
}

const cli = new Command({ name: "fv", description: "CBMC proofs, TLC models, bounded CBMC/ESBMC harnesses and Rocq proofs", options: [
    { name: "only", type: "string", placeholder: "names", description: "comma-separated proof, model or mutant names" },
    { name: "mutants", description: "run the mutants instead of the proofs" },
    { name: "cbmc", description: "CBMC only" },
    { name: "tla", description: "TLC only" },
    { name: "fetch", description: "download and verify the pinned tla2tools.jar" },
    { name: "jobs", type: "string", placeholder: "n", description: "parallel CBMC runs" },
    { name: "list", description: "print names" },
    { name: "bounded", description: "bounded CBMC and ESBMC harnesses only" },
    { name: "rocq", description: "Rocq proofs and their differential test only" },
    { name: "deep", description: "also run the deep bounded harnesses" },
    { name: "strict", description: "bounded UNWIND and TIMEOUT fail too" },
    { name: "tool", type: "string", placeholder: "cbmc|esbmc", description: "bounded harnesses: one tool only" },
    { name: "define", type: "string", placeholder: "A=1,B=2", description: "bounded harnesses: override header defines" },
    { name: "timeout", type: "string", placeholder: "s", description: "bounded harnesses: seconds per run" },
] });
const parsed = cli.parse();
if (parsed.action === "help") { print(cli.help()); sys.exit(0); }
const opts = parsed.options;
if (opts.list) { for (const n of bNames()) print(`bounded ${n}`); for (const p of PROOFS) print(p.name); for (const m of MUTANTS) print(`mutant ${m.id}`); for (const m of TLA) print(m.name); for (const m of TLA_MUTANTS) print(`mutant ${m.id}`); print("rocq"); for (const m of ROCQ_MUTANTS) print(`mutant ${m.id}`); sys.exit(0); }
const want = opts.only ? new Set(opts.only.split(",")) : null;
const t0 = monotonicNano();
const results = [];
const record = (kind, name, expect, r) => {
    const ok = r.status === expect;
    results.push({ kind, name, ok, status: r.status, secs: r.secs });
    print(`${ok ? "ok  " : "BAD "} ${kind.padEnd(7)} ${name.padEnd(28)} ${r.status.padEnd(5)} ${r.secs.toFixed(1).padStart(6)}s  ${r.note}`);
};
async function pool(items, n, fn) {
    let i = 0;
    await Promise.all(Array.from({ length: Math.min(n, items.length) }, async () => { while (i < items.length) await fn(items[i++]); }));
}
const jobs = Number(opts.jobs || 8);
const onlyB = !!opts.bounded, onlyR = !!opts.rocq, wantTla = !opts.cbmc && !onlyB && !onlyR, wantCbmc = !opts.tla && !onlyB && !onlyR;
const wantBounded = !onlyR && (onlyB || (!opts.cbmc && !opts.tla)), wantRocq = onlyR || (!onlyB && !opts.cbmc && !opts.tla);
if (opts.fetch) { try { await fetchJar(); print(`fetched ${JAR} sha256 ${PIN.sha256}`); } catch (e) { print(`FAIL fetch: ${e.message}`); sys.exit(1); } }

if (wantCbmc) {
    if (!opts.mutants) {
        const pick = PROOFS.filter((p) => !want || want.has(p.name));
        await pool(pick, jobs, async (p) => record("proof", p.name, "PASS", await runCbmc(p, [], p.name)));
    } else {
        const pick = MUTANTS.filter((m) => !want || want.has(m.id));
        await pool(pick, jobs, async (m) => {
            const proof = PROOFS.find((p) => p.name === m.proof);
            if (!proof) { record("mutant", m.id, "FAIL", { status: "ERROR", secs: 0, note: `no proof ${m.proof}` }); return; }
            try { record("mutant", m.id, "FAIL", await runCbmc(proof, [{ file: m.file, old: m.old, new: m.new }], `mut-${m.id}`)); } catch (e) { record("mutant", m.id, "FAIL", { status: "ERROR", secs: 0, note: e.message }); }
        });
    }
}
if (wantTla && (!want || TLA.some((m) => want.has(m.name)) || TLA_MUTANTS.some((m) => want.has(m.id)))) {
    const haveJar = PIN.sha256 && JAVA && await jarOk();
    const tlaJobs = !opts.mutants ? TLA.filter((m) => !want || want.has(m.name)) : TLA_MUTANTS.filter((m) => !want || want.has(m.id));
    if (!haveJar && tlaJobs.length) {
        print(`BAD  tla     tla2tools.jar missing or sha256 mismatch (run: ./dynajs tools/fv.js --fetch); TLC models not checked`);
        results.push({ kind: "tla", name: "jar", ok: false, status: "MISSING", secs: 0 });
    } else if (!opts.mutants) {
        for (const m of tlaJobs) record("model", m.name, "PASS", await runTla(m, `tests/fv/tla/${m.name}.tla`, `tests/fv/tla/${m.name}.cfg`, m.name));
    } else {
        for (const m of tlaJobs) {
            const dir = `${MUT}/${m.id}`;
            file.removeAll(new Path(dir));
            file.makeDir(new Path(dir), { recursive: true });
            const src = readOrNull(`tests/fv/tla/${m.spec}.tla`);
            if (src.split(m.old).length - 1 !== 1) { record("mutant", m.id, "FAIL", { status: "ERROR", secs: 0, note: "edit text does not match exactly once" }); continue; }
            file.writeFile(`${dir}/${m.spec}.tla`, src.replace(m.old, () => m.new));
            file.writeFile(`${dir}/${m.spec}.cfg`, readOrNull(`tests/fv/tla/${m.spec}.cfg`));
            record("mutant", m.id, "FAIL", await runTla(m, `${dir}/${m.spec}.tla`, `${dir}/${m.spec}.cfg`, `mut-${m.id}`));
        }
    }
}
if (wantBounded) {
    const defOpt = String(opts.define || "").split(",").filter(Boolean), tmo = Number(opts.timeout || 0), toolSel = opts.tool || "";
    const bjobs = Number(opts.jobs || sys.getEnv("FORMAL_JOBS") || 4);
    const rec = (kind, n, t, r, ok) => {
        results.push({ kind, name: `${n}.${t}`, ok, status: r.v, secs: r.secs });
        print(`${ok ? "ok  " : "BAD "} ${kind.padEnd(7)} ${(n + "." + t).padEnd(34)} ${r.v.padEnd(8)} ${r.secs.toFixed(1).padStart(6)}s  ${r.note ?? ""}`);
    };
    if (!opts.mutants) {
        const items = [];
        for (const n of bNames()) {
            const h = bHeader(`${BDIR}/${n}.c`, defOpt);
            if (want ? !want.has(n) : (!opts.deep && h.deep)) continue;
            for (const t of h.tools.filter((x) => !toolSel || x === toolSel)) items.push({ n, t });
        }
        await pool(items, bjobs, async ({ n, t }) => { const r = await bRun(n, t, n, null, defOpt, tmo); rec("bounded", n, t, r, r.v === "PROVED" || (!opts.strict && (r.v === "UNWIND" || r.v === "TIMEOUT"))); });
    } else {
        const rows = (readOrNull(`${BDIR}/mutants.tsv`) ?? "").split("\n").filter((l) => l && !l.startsWith("#")).map((l) => l.split("\t"));
        const items = rows.filter(([name, hn, t]) => (!want || want.has(name) || want.has(hn)) && (!toolSel || toolSel === t));
        await pool(items, bjobs, async ([name, hn, t, f, old, nw]) => {
            try { const r = await bRun(hn, t, `mut-${name}`, bOverlay(`mut-${name}`, { file: f, old, new: nw }), defOpt, tmo); rec("bmutant", name, t, r, r.v === "CEX"); }
            catch (e) { rec("bmutant", name, t, { v: "ERROR", note: e.message, secs: 0 }, false); }
        });
    }
}
const rocqPick = !want ? ROCQ_MUTANTS : ROCQ_MUTANTS.filter((m) => want.has(m.id) || want.has("rocq"));
if (wantRocq && (!want || (opts.mutants ? rocqPick.length : want.has("rocq")))) {
    const tools = await rTools();
    const row = (name, expect, r, ok = r.status === expect) => {
        results.push({ kind: "rocq", name, ok, status: r.status, secs: r.secs });
        print(`${ok ? "ok  " : "BAD "} ${(opts.mutants ? "rmutant" : "rocq").padEnd(7)} ${name.padEnd(28)} ${r.status.padEnd(8)} ${r.secs.toFixed(1).padStart(6)}s  ${r.note}`);
    };
    if (tools.skip) {
        print(`SKIP rocq    ${tools.skip}`);
        dlog("SKIP", "rocq", tools.skip);
    } else if (!opts.mutants) {
        const b = await rTimed("proofs", () => rBuild("proofs", null));
        row("proofs.compile", "PASS", b);
        if (b.status === "PASS") {
            row("proofs.assumptions", "PASS", await rTimed("audit", () => rAudit("proofs", b)));
            if (tools.chk) row("proofs.checker", "PASS", await rTimed("chk", () => rCheck("proofs", b, tools.chk)));
            else print("SKIP rocq    rocqchk not found: compiled proofs not re-checked");
            const d = await rTimed("diff", async () => (await rDriver("proofs", b, tools)) ?? rDiff("proofs", b, tools, null));
            row("c.differential", "PASS", d);
        }
    } else {
        const ref = await rTimed("ref", () => rBuild("ref", null, ["Extract"]));
        if (ref.status === "PASS") Object.assign(ref, await rDriver("ref", ref, tools) ?? {});
        if (ref.status !== "PASS") row("ref", "PASS", ref);
        await pool(rocqPick.filter((m) => m.at !== "diff" || ref.status === "PASS"), Number(opts.jobs || 4), async (m) => {
            const r = m.at === "diff"
                ? await rTimed(m.id, () => rDiff(m.id, ref, tools, { file: m.file, old: m.old, new: m.new }, 1))
                : await rTimed(m.id, async () => {
                    const b = await rBuild(m.id, m);
                    return b.status === "PASS" ? rAudit(m.id, b) : b;
                });
            const expect = m.at === "diff" ? "MISMATCH" : "FAIL";
            row(m.id, expect, r, r.status === expect && r.at === m.at);
        });
    }
}
const bad = results.filter((r) => !r.ok).length;
print(`fv: ${results.length - bad}/${results.length} as expected in ${secsSince(t0).toFixed(1)}s wall`);
sys.exit(bad ? 1 : 0);
