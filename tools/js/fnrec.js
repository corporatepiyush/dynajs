// library: imported by tools/coverage-map.js and tools/js/fnkey-selftest.js
// tools/js/fnrec.js -- per-suite function records and their content keys (CLAUDE.md rule 37a).
//
// A record is the list of functions the coverage engine saw one suite execute ("tu.c:name" for statics) plus the key
// those functions had when measured. key = global (toolchain, flags, linked libraries, engine-core sources, constructor
// bodies, runner scripts) + the residue of every source compiled into an executed object (and of objects whose data it
// references) + the text of every executed function + every repo file the suite imports or names. A record is usable
// only while its key still equals the stored one. null key = no usable record: the caller keys on the whole binary.
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { sha1Hex } from "dyna:hash";
import { splitC, relativeImports, pathLiterals, normalizePath, bareName, CORE_RE, TOP_DIRS, walkedTop } from "./fnkey.js";

export const RUNNER_FILES = ["tools/run-suite.sh", "tools/test-slot.sh", "tools/bounded-run.sh", "tools/run-tests-parallel.sh"];
const OTHER_BINARY = [/\.obj[a-z0-9-]*\/(dynajs|bin\/|test|ctest|fuzz)/, /["'`]clang["'`]|\bclang\s+-/, /\.so["'`]/];
const NEW_ENV = /\benv\s*:(?!\s*(null|undefined)\b)/;
const SKIP_DIR = /^(\.obj|\.agent-work|\.git|test262|node_modules|tmp(\/|$))/;
const BUNDLE = "dynajs.d.ts";

const read = (p) => { try { return file.readFile(p); } catch (e) { return null; } };
const bytes = (p) => { try { return file.readBytes(p); } catch (e) { return null; } };
const stat = (p) => { try { return file.stat(p); } catch (e) { return null; } };
const sh = (script) => { const r = sys.exec("/bin/bash", ["-c", script], { maxBuffer: 256 << 20 }); if (r.code !== 0) throw new Error("fnrec: " + script.slice(0, 120) + ": " + String(r.stderr).slice(0, 400)); return String(r.stdout); };
const h = (s) => sha1Hex(s).slice(0, 20);

export function listTree(root, rel) {
    const st = stat(root + "/" + rel);
    if (!st) return [];
    if (!st.isDir) return [rel];
    const out = [];
    for (const e of file.readDir(root + "/" + rel)) {
        if (e.name === ".DS_Store" || SKIP_DIR.test(e.name)) continue;
        const p = rel + "/" + e.name;
        if (e.isDir) out.push(...listTree(root, p));
        else out.push(p);
    }
    return out.sort();
}

export function parseRules(text, objDir) {
    const out = new Map();
    let tgt = null, src = null;
    for (const line of text.split("\n")) {
        const m = /^([^\s:][^:]*\.o):\s*(\S+)/.exec(line);
        if (m) { tgt = m[1]; src = m[2]; continue; }
        if (tgt && tgt.startsWith(objDir + "/") && /-c -o \$@ \$</.test(line)) out.set(tgt, { src, cmd: line.replace(/^\t@/, "") });
    }
    return out;
}

export function parseDeps(text) {
    const first = text.replace(/\\\n/g, " ").split("\n")[0];
    return first.slice(first.indexOf(":") + 1).split(/\s+/).filter(Boolean);
}

export function parseNm(text) {
    const defs = new Map(), undef = new Map(), data = new Map();
    for (const line of text.split("\n")) {
        const m = /^(.*\.o): (\S+) (\S)(?: |$)/.exec(line);
        if (!m) continue;
        const [, obj, raw, type] = m;
        const name = raw.replace(/^_/, "");
        if (type === "U") { if (!undef.has(obj)) undef.set(obj, []); undef.get(obj).push(name); continue; }
        if (!defs.has(name)) defs.set(name, []);
        defs.get(name).push(obj);
        if ("DSBCR".includes(type)) data.set(name, obj);
    }
    return { defs, undef, data };
}

export function loadModel(root, opts = {}) {
    const objDir = opts.objDir || ".obj/release";
    const demoted = new Set(opts.demoted || []);
    const flags = read(root + "/" + objDir + "/flags.env"), rules = read(root + "/" + objDir + "/rules.mk"), list = read(root + "/" + objDir + "/objs.list");
    if (flags === null || rules === null || list === null) return { stale: "no " + objDir + " build records: run ./build.sh " + (objDir === ".obj/release" ? "release" : "san") };
    const cmds = parseRules(rules, objDir);
    const objs = [...new Set([...list.split(/\s+/).filter(Boolean), objDir + "/src/dyna-cli.o", objDir + "/src/dyna-repl.o"])].filter((o) => cmds.has(o)).sort();
    if (objs.length < (opts.minObjects ?? 100)) return { stale: "only " + objs.length + " objects with a compile rule in " + objDir };
    const mt = new Map();
    const mtime = (p) => { if (!mt.has(p)) { const s = stat(p.startsWith("/") ? p : root + "/" + p); mt.set(p, s ? s.mtimeMs : -1); } return mt.get(p); };
    const bin = opts.bin === undefined ? "dynajs" : opts.bin;
    const tus = new Map(), byTu = new Map();
    let old = null;
    for (const o of objs) {
        const d = read(root + "/" + o.replace(/\.o$/, ".o.d"));
        if (d === null) return { stale: "no dependency file for " + o };
        const deps = [];
        for (let p of parseDeps(d)) {
            if (p.startsWith(root + "/")) p = p.slice(root.length + 1);
            if (p.startsWith("/")) continue;
            p = normalizePath(p);
            if (p === ".obj/repl_src.inc") p = "repl.js";
            if (p.startsWith(".obj")) continue;
            const m = mtime(p);
            if (m < 0) old = old || p + " is gone: rebuild";
            else if (opts.checkTimes !== false && m > mtime(o)) old = old || p + " is newer than " + o + ": rebuild";
            deps.push(p);
        }
        if (bin && opts.checkTimes !== false && mtime(o) > mtime(bin)) old = old || o + " is newer than " + bin + ": relink";
        if (old !== null && !opts.lenient) return { stale: old };
        tus.set(o, { deps, cmd: cmds.get(o).cmd.split(root).join("."), src: cmds.get(o).src });
        const base = cmds.get(o).src.slice(cmds.get(o).src.lastIndexOf("/") + 1);
        if (!byTu.has(base)) byTu.set(base, []);
        byTu.get(base).push(o);
    }
    const nm = parseNm(sh("cd '" + root + "' && /usr/bin/nm -A -P " + objs.join(" ")));
    const info = new Map();
    const fileInfo = (p) => {
        let x = info.get(p);
        if (x) return x;
        if (/\.(c|h|inc)$/.test(p) && !demoted.has(p)) {
            const s = splitC(read(root + "/" + p) || "");
            const units = new Map();
            for (const [n, t] of s.units) units.set(n, h(t));
            x = { res: h(s.residue), units, ctor: s.ctor };
        } else {
            const b = bytes(root + "/" + p);
            const whole = b === null ? "-" : h(b);
            const units = new Map();
            if (demoted.has(p)) for (const n of splitC(read(root + "/" + p) || "").units.keys()) units.set(n, whole);
            x = { res: whole, units, ctor: "" };
        }
        info.set(p, x);
        return x;
    };
    const all = new Set();
    for (const t of tus.values()) for (const d of t.deps) all.add(d);
    const core = [], ctors = [];
    for (const p of [...all].sort()) {
        if (CORE_RE.test(p)) { const b = bytes(root + "/" + p); core.push(p + ":" + h(b)); }
        const c = fileInfo(p).ctor;
        if (c) ctors.push(p + ":" + h(c));
    }
    const env = flags.split(root).join(".");
    const cc = /^CC=(\S+)/m.exec(env);
    const tool = opts.tool ?? sh((cc ? cc[1] : "clang") + " --version; uname -sm");
    const libs = opts.libs ?? (bin ? sh("cd '" + root + "' && for l in $(/usr/bin/otool -L " + bin + " | awk 'NR>1 && $1 !~ /^\\/(usr\\/lib|System)\\// {print $1}'); do shasum \"$l\"; done") : "");
    const runner = RUNNER_FILES.map((p) => p + ":" + h(read(root + "/" + p) || "-"));
    const global = h([tool, env, libs, "core", ...core, "ctor", ...ctors, "runner", ...runner].join("\n"));
    const edges = new Map();
    const dataEdges = (o) => {
        let e = edges.get(o);
        if (e) return e;
        e = [];
        for (const n of nm.undef.get(o) || []) { const d = nm.data.get(n); if (d && d !== o) e.push(d); }
        edges.set(o, e);
        return e;
    };
    const objsOf = new Map();
    const objsFor = (prof) => {
        let r = objsOf.get(prof);
        if (r) return r;
        const { tu, name } = bareName(prof);
        if (tu !== null) r = byTu.get(tu) || null;
        else r = nm.defs.get(name) || null;
        objsOf.set(prof, r);
        return r;
    };
    const unitCache = new Map();
    const unitText = (prof) => {
        let r = unitCache.get(prof);
        if (r !== undefined) return r;
        const objsHit = objsFor(prof), { name } = bareName(prof);
        if (!objsHit) r = prof + " ?";
        else {
            const found = new Set();
            for (const o of objsHit) for (const d of tus.get(o) ? tus.get(o).deps : []) { const u = fileInfo(d).units.get(name); if (u) found.add(d + "=" + u); }
            r = prof + " " + [...found].sort().join(",");
        }
        unitCache.set(prof, r);
        return r;
    };
    return { ...jsModel(root), objDir, tus, nm, old, global, fileInfo, objsFor, dataEdges, unitText, closureCache: new Map() };
}

export function unitsKey(model, names) {
    const seen = new Set(), queue = [], texts = [];
    for (const n of [...new Set(names)].sort()) {
        const objs = model.objsFor(n);
        if (objs) for (const o of objs) if (!seen.has(o)) { seen.add(o); queue.push(o); }
        texts.push(model.unitText(n));
    }
    while (queue.length) for (const d of model.dataEdges(queue.pop())) if (!seen.has(d)) { seen.add(d); queue.push(d); }
    const sig = [...seen].sort().join(" ");
    let res = model.closureCache.get(sig);
    if (res === undefined) {
        const files = new Set(), cmds = [];
        for (const o of [...seen].sort()) { const t = model.tus.get(o); if (!t) continue; cmds.push(t.cmd); for (const d of t.deps) files.add(d); }
        res = h([...cmds, ...[...files].sort().map((f) => f + ":" + model.fileInfo(f).res)].join("\n"));
        model.closureCache.set(sig, res);
    }
    return h(res + "\n" + texts.join("\n"));
}

function scanOne(model, p) {
    let s = model.scanCache.get(p);
    if (s) return s;
    const text = read(model.root + "/" + p) || "";
    const dir = p.includes("/") ? p.slice(0, p.lastIndexOf("/")) : "";
    const files = new Set(), js = new Set();
    let bundle = false;
    const isJs = (f) => /\.(m?js)$/.test(f) && /^(tests|tools|examples)\//.test(f);
    for (const rel of relativeImports(text)) {
        const q = normalizePath(dir + "/" + rel);
        files.add(q);
        if (isJs(q)) js.add(q);
    }
    for (const w of pathLiterals(text)) {
        if (w.startsWith("/") || SKIP_DIR.test(w) || w === "dynajs") continue;
        let q = null;
        for (const c of w.startsWith("../") ? [normalizePath(dir + "/" + w)] : [normalizePath(w), normalizePath(dir + "/" + w)]) if (c && stat(model.root + "/" + c)) { q = c; break; }
        if (q === null) continue;
        if (TOP_DIRS.has(q) || q === "." || q === "") continue;
        if (q === BUNDLE) { bundle = true; continue; }
        files.add(q);
        if (isJs(q)) js.add(q);
    }
    let why = null, env = false;
    const code = text.split("\n").filter((l) => !/^\s*\/\//.test(l)).join("\n");
    if (bundle) for (const f of model.dtsSources()) files.add(f);
    const walked = walkedTop(code);
    if (walked) files.add(walked);
    if (NEW_ENV.test(code) && !/extendEnv/.test(code)) env = true;
    if (OTHER_BINARY.some((re) => re.test(code))) why = "uses another binary";
    s = { files: [...files], js: [...js], why, env };
    model.scanCache.set(p, s);
    return s;
}

export function inputsOf(model, suite) {
    const seen = new Set([suite]), queue = [suite], files = new Set();
    let why = null, env = false;
    while (queue.length) {
        const p = queue.pop(), s = scanOne(model, p);
        why = why || (s.why && p + " " + s.why);
        env = env || s.env;
        for (const f of s.files) files.add(f);
        for (const f of s.js) if (!seen.has(f)) { seen.add(f); queue.push(f); }
    }
    files.add(suite);
    return { files: [...files].sort(), why, env };
}

export function jsModel(root) {
    let dts = null;
    const dtsSources = () => dts || (dts = [...listTree(root, "src").filter((p) => p.endsWith(".d.ts")), "tools/dts-order.tsv"].filter((p) => stat(root + "/" + p)));
    return { root, dtsSources, inputCache: new Map(), scanCache: new Map() };
}

export function inputStamp(model, suite) { return inputsKey(model, inputsOf(model, suite).files); }

export function inputsKey(model, files) {
    const out = [];
    for (const f of files) {
        let x = model.inputCache.get(f);
        if (x === undefined) {
            const st = stat(model.root + "/" + f);
            if (!st) x = f + ":-";
            else if (st.isDir) x = f + "/:" + h(listTree(model.root, f).map((p) => p + ":" + h(bytes(model.root + "/" + p) || "-")).join("\n"));
            else x = f + ":" + h(bytes(model.root + "/" + f) || "-");
            model.inputCache.set(f, x);
        }
        out.push(x);
    }
    return h(out.join("\n"));
}

export function suiteKey(model, suite, names) {
    const inp = inputsOf(model, suite);
    if (inp.why) return { key: null, why: inp.why };
    for (const n of names) if (!model.objsFor(n)) return { key: null, why: "no object defines " + n };
    return { key: "f2-" + h([model.global, unitsKey(model, names), inputsKey(model, inp.files)].join("\n")), why: null };
}

export function manifestKey(manifest, names, readText, demoted, cache) {
    const split = (p) => {
        let x = cache.get(p);
        if (x === undefined) {
            const s = splitC(readText(p) || "");
            x = s.ok ? { res: h(s.residue), units: new Map([...s.units].map(([n, t]) => [n, h(t)])), ctor: s.ctor } : null;
            cache.set(p, x);
        }
        return x;
    };
    const out = [], parts = [];
    const ran = new Set(names.split("\n").filter(Boolean).map((p) => bareName(p).name));
    for (const line of manifest.split("\n")) {
        const m = /^F\t([^\t]+)\t/.exec(line);
        const x = m && /\.(c|h|inc)$/.test(m[1]) && !m[1].startsWith("/") && !demoted.has(m[1]) && !CORE_RE.test(m[1]) ? split(m[1]) : null;
        if (x === null || (x.units.size && ![...x.units.keys()].some((n) => ran.has(n)))) { out.push(line); continue; }
        out.push("F\t" + m[1] + "\tresidue " + x.res + (x.ctor ? " ctor " + h(x.ctor) : ""));
        parts.push([m[1], x.units]);
    }
    for (const n of [...ran].sort())
        out.push("U\t" + n + "\t" + parts.map(([f, u]) => (u.has(n) ? f + "=" + u.get(n) : "")).filter(Boolean).join(","));
    return "k4-" + h(out.join("\n"));
}

export function loadRecords(dir) {
    const names = (read(dir + "/names.txt") || "").split("\n");
    if (names[names.length - 1] === "") names.pop();
    const records = new Map();
    for (const line of (read(dir + "/records.tsv") || "").split("\n")) {
        if (!line) continue;
        const [suite, key, ids] = line.split("\t");
        records.set(suite, { key, ids: ids ? ids.split(",") : [] });
    }
    const demoted = (read(dir + "/demoted.txt") || "").split("\n").filter(Boolean);
    return { dir, names, ids: new Map(names.map((n, i) => [n, i])), records, demoted };
}

export function recordNames(store, suite) {
    const r = store.records.get(suite);
    return r ? r.ids.map((i) => store.names[+i]) : null;
}

export function setRecord(store, suite, key, names) {
    const ids = [...new Set(names)].sort().map((n) => {
        let i = store.ids.get(n);
        if (i === undefined) { i = store.names.length; store.names.push(n); store.ids.set(n, i); }
        return i;
    });
    store.records.set(suite, { key, ids: ids.map(String) });
}

export function saveRecords(store) {
    file.makeDir(store.dir, { recursive: true });
    const put = (name, text) => { const p = store.dir + "/" + name; file.writeFile(p + ".tmp", text); file.rename(p + ".tmp", p); };
    put("names.txt", store.names.join("\n") + "\n");
    put("records.tsv", [...store.records.keys()].sort().map((s) => { const r = store.records.get(s); return s + "\t" + r.key + "\t" + r.ids.join(","); }).join("\n") + "\n");
    put("demoted.txt", store.demoted.join("\n") + (store.demoted.length ? "\n" : ""));
}

export function currentKeys(model, store, suites) {
    const out = new Map();
    for (const s of suites) {
        const names = recordNames(store, s);
        if (names === null) { out.set(s, { key: null, state: "none", why: "no record" }); continue; }
        const k = suiteKey(model, s, names);
        if (k.key === null) out.set(s, { key: null, state: "fallback", why: k.why });
        else if (k.key !== store.records.get(s).key) out.set(s, { key: null, state: "stale", why: "changed since measured" });
        else out.set(s, { key: k.key, state: "ok", why: null });
    }
    return out;
}
