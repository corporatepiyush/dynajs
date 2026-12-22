// Usage: ./dynajs tools/mutate.js MUTANTS.json [--jobs N] [--san] [--fresh] -- isolated mutation proof (CLAUDE.md section 4, "Mutation proof").
// MUTANTS.json is an array of { name, file, from, to, specs: [FILE.js...] }: `from` must occur exactly once in `file` (a .c translation unit).
// Each mutant is compiled alone (its rules.mk command) into a scratch object, linked with the existing objects into a scratch binary and checked
// by its covering specs only, in parallel on a WorkerPool. The source tree is never touched. Results go to .agent-work/manual-run/mutants.tsv;
// a mutant whose key (file text, mutation, spec text, clean binary) is unchanged and was killed is skipped. Exit 1 on a survivor or a build failure.
import * as sys from "dyna:sys";
import * as file from "dyna:file";
import { blake3Hex } from "dyna:hash";

const args = scriptArgs.slice(1);
const usage = () => { print("usage: mutate.js MUTANTS.json [--jobs N] [--san] [--fresh]"); sys.exit(2); };
if (!args.length || args[0].startsWith("--")) usage();
let jobs = Math.max(1, Math.min(8, (sys.cpuInfo().threads || 4) >> 1)), san = false, fresh = false;
for (let i = 1; i < args.length; i++) {
    if (args[i] === "--jobs" && args[i + 1]) jobs = Math.max(1, Number(args[++i]));
    else if (args[i] === "--san") san = true;
    else if (args[i] === "--fresh") fresh = true;
    else usage();
}
const ROOT = sys.cwd(), flavor = san ? ".obj-san" : ".obj/release", cleanBin = san ? ".obj-san/dynajs" : "./dynajs";
const LEDGER = ".agent-work/manual-run/mutants.tsv", SCRATCH = ".agent-work/mutate-scratch";
const list = JSON.parse(file.readFile(args[0]));
if (!Array.isArray(list) || !list.length) { print("mutate: the mutant list is empty"); sys.exit(2); }

const rules = file.readFile(`${flavor}/rules.mk`).split("\n");
const objs = rules.find((l) => l.startsWith("all:")).slice(4).trim().split(/\s+/);
const cmds = new Map();
for (let i = 0; i < rules.length; i++) {
    const m = /^(\S+)\.o: (\S+\.c)$/.exec(rules[i]);
    if (!m) continue;
    for (let j = i + 1; j < Math.min(i + 6, rules.length); j++) {
        const c = /^\t@(.*) -MMD -MP -MF \$@\.d -c -o \$@ \$<$/.exec(rules[j]);
        if (c) { cmds.set(m[2], { cmd: c[1], obj: m[1] + ".o" }); break; }
    }
}
for (const extra of [".obj/release/src/dyna-cli.o", ".obj/release/src/dyna-repl.o"]) if (!objs.includes(extra) && !san) objs.push(extra);
if (san) for (const extra of [".obj-san/src/dyna-cli.o", ".obj-san/src/dyna-repl.o"]) if (!objs.includes(extra)) objs.push(extra);

const st = file.stat ? file.stat(cleanBin) : null;
const binKey = st ? `${st.size}:${st.mtimeMs}` : "none";
const ledger = new Map();
if (file.exists(LEDGER)) for (const l of file.readFile(LEDGER).split("\n")) { const p = l.split("\t"); if (p.length >= 3) ledger.set(p[0], p[1]); }

const todo = [], rows = [];
list.forEach((m, i) => {
    const bad = (why) => { rows.push([m.name, m.file, "-", "INVALID", why, 0]); };
    const unit = cmds.get(m.file);
    if (!unit) return bad("not a translation unit in " + flavor + "/rules.mk (mutate the .c file that includes the code)");
    if (!Array.isArray(m.specs) || !m.specs.length) return bad("no covering spec");
    const text = file.readFile(m.file), n = text.split(m.from).length - 1;
    if (n !== 1) return bad(`from occurs ${n} times, must be exactly once`);
    if (m.from === m.to) return bad("from equals to");
    const mutated = text.replace(m.from, () => m.to);
    const key = blake3Hex([text, m.from, m.to, ...m.specs.map((s) => file.readFile(s)), binKey, san ? "san" : "rel"].join("\0"));
    if (!fresh && ledger.get(key) === "killed") { rows.push([m.name, m.file, m.specs.join(","), "killed (ledger)", "", 0]); return; }
    const slash = m.file.lastIndexOf("/");
    todo.push({ key, id: i, name: m.name, file: m.file, base: m.file.slice(slash + 1), dir: ROOT + "/" + m.file.slice(0, slash), text: mutated, cmd: unit.cmd, objPath: unit.obj, objs, flavor, specs: m.specs, scratch: SCRATCH, timeoutMs: 240000 });
});

file.makeDir(new file.Path(SCRATCH), { recursive: true });
const t0 = Date.now();
const pool = new WorkerPool({ size: Math.min(jobs, Math.max(1, todo.length)) });
const results = await Promise.all(todo.map((j) => pool.run(ROOT + "/tools/js/mutate-task.js", j).then((r) => ({ ...r, key: j.key, specs: j.specs }), (e) => ({ name: j.name, file: j.file, key: j.key, specs: j.specs, status: "BUILD FAILED", detail: "task error: " + String(e && e.message), secs: 0 }))));
await pool.close();

const out = [];
for (const r of results) { rows.push([r.name, r.file, r.specs.join(","), r.status, r.detail, r.secs]); out.push(`${r.key}\t${r.status === "killed" ? "killed" : r.status}\t${r.name}`); }
if (out.length) { const prev = file.exists(LEDGER) ? file.readFile(LEDGER) : ""; file.writeFile(LEDGER, prev + out.join("\n") + "\n"); }
print("mutant\tfile\tspecs\tresult\tdetail\tsecs");
for (const r of rows) print(r.map((x) => (typeof x === "number" ? x.toFixed(1) : x)).join("\t"));
const bad = rows.filter((r) => /SURVIVED|BUILD FAILED|INVALID/.test(r[3])).length;
print(`mutate: ${rows.length} mutants, ${rows.filter((r) => /^killed/.test(r[3])).length} killed, ${bad} not killed, wall ${((Date.now() - t0) / 1000).toFixed(1)}s, ${jobs} jobs`);
sys.exit(bad ? 1 : 0);
