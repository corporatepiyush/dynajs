// library: imported by tools/coverage-map.js (suite selection by function-level dependencies)
// tools/js/fndeps.js -- which suites depend on a changed file (CLAUDE.md rule 37a). Pure: tools/coverage-map.js feeds it
// the records, the build model, the file-level map and a file reader. Every fallback only widens; each pick says why.
//
// C source: suites whose record names a function of an object built from it (or including it). A file no record runs
// falls back to its module, else the callers of its symbols (transitive), else its directory, else every suite.
// Anything: suites that import, name or walk the file, `// covers: c:FILE`, and the file itself when it is a suite.
import { splitC, bareName, CORE_RE } from "./fnkey.js";

const C_RE = /\.(c|h|inc)$/;
const UNBUILT_BY_DESIGN = /^src\/(fuzz|compat)\//;
const EVERY_RE = /^build\.sh$/;

const base = (p) => p.slice(p.lastIndexOf("/") + 1);
const dirOf = (p) => p.slice(0, p.lastIndexOf("/") + 1);
const push = (m, k, v) => { const a = m.get(k); if (a === undefined) m.set(k, [v]); else a.push(v); };

function ancestors(f) {
    const out = [f];
    for (let i = f.lastIndexOf("/"); i > 0; i = f.lastIndexOf("/", i - 1)) out.push(f.slice(0, i));
    return out;
}

export function depIndex(model, store) {
    const byObj = new Map(), byDep = new Map(), own = new Map(), symsOf = new Map(), usersOf = new Map(), dataOf = new Map();
    for (let i = 0; i < store.names.length; i++) for (const o of model.objsFor(store.names[i]) || []) push(byObj, o, i);
    for (const [o, t] of model.tus) {
        push(own, t.src, o);
        for (const d of t.deps) push(byDep, d, o);
    }
    for (const [name, objs] of model.nm.defs) for (const o of objs) push(symsOf, o, name);
    for (const [o, names] of model.nm.undef) for (const n of names) push(usersOf, n, o);
    for (const [name, o] of model.nm.data) push(dataOf, o, name);
    const recs = [];
    for (const [s, r] of store.records) recs.push([s, Int32Array.from(r.ids)]);
    return { model, names: store.names, recs, byObj, byDep, own, symsOf, usersOf, dataOf, units: new Map() };
}

function unitsOf(ix, file, readText) {
    let u = ix.units.get(file);
    if (u === undefined) {
        u = splitC(readText(file) || "").units;
        ix.units.set(file, u);
    }
    return u;
}

function runners(ix, ids) {
    if (!ids.size) return [];
    const mark = new Uint8Array(ix.names.length);
    for (const i of ids) mark[i] = 1;
    const out = [];
    for (const [s, a] of ix.recs) if (a.some((i) => mark[i] === 1)) out.push(s);
    return out;
}

function namesIn(ix, objs, into) {
    for (const o of objs) for (const i of ix.byObj.get(o) || []) into.add(i);
    return into;
}

function users(ix, objs, symsByObj) {
    const out = new Map();
    for (const o of objs) for (const sym of symsByObj.get(o) || []) for (const u of ix.usersOf.get(sym) || []) {
        if (objs.includes(u)) continue;
        let s = out.get(u);
        if (s === undefined) out.set(u, s = new Set());
        s.add(sym);
    }
    return out;
}

function mentioning(ix, obj, syms, readText) {
    const t = ix.model.tus.get(obj), re = new RegExp("\\b(?:" + [...syms].join("|") + ")\\b"), out = [];
    const units = new Map();
    for (const d of t.deps) if (d === t.src || d.endsWith(".inc.c")) for (const [n, text] of unitsOf(ix, d, readText)) units.set(n, (units.get(n) || "") + text);
    for (const i of ix.byObj.get(obj) || []) {
        const text = units.get(bareName(ix.names[i]).name);
        if (text !== undefined && re.test(text)) out.push(i);
    }
    return out;
}

function callers(ix, from, readText) {
    const ids = new Set(), seen = new Set(from);
    let frontier = from;
    while (frontier.length) {
        const next = [];
        for (const [o, syms] of users(ix, frontier, ix.symsOf)) {
            if (seen.has(o)) continue;
            seen.add(o);
            if (!ix.byObj.has(o)) { next.push(o); continue; }
            const hit = mentioning(ix, o, syms, readText);
            for (const i of hit.length ? hit : ix.byObj.get(o)) ids.add(i);
        }
        frontier = next;
    }
    return ids;
}

function fileNames(ix, f, readText) {
    const own = ix.own.get(f), inc = ix.byDep.get(f);
    if (own) {
        const ids = namesIn(ix, own, new Set());
        for (const [o, syms] of users(ix, own, ix.dataOf)) for (const i of mentioning(ix, o, syms, readText)) ids.add(i);
        return ids;
    }
    if (inc) return namesIn(ix, inc, new Set());
    const ids = new Set(), units = unitsOf(ix, f, readText), tu = base(f);
    for (let i = 0; i < ix.names.length; i++) {
        const n = bareName(ix.names[i]);
        if (n.tu === tu && units.has(n.name)) ids.add(i);
    }
    return ids;
}

export function depSelect(ix, files, ctx) {
    const { suites, map, covers, inputs, readText, moduleOf, touched, runnerFiles } = ctx;
    const why = new Map(), isSuite = new Set(suites);
    const add = (s, r) => { if (isSuite.has(s) && !why.has(s)) why.set(s, r); };
    const every = (r) => { for (const s of suites) add(s, r); };
    const recorded = new Set(ix.recs.map((r) => r[0]));
    const moduleAdd = (mod, f) => {
        let n = 0;
        for (const s of suites) if (s.startsWith("tests/" + mod + "/")) { add(s, "module tests/" + mod + "/ for " + f); n++; }
        for (const [s, cv] of covers) if (cv.some((c) => c === "dyna:" + mod || c.startsWith("dyna:" + mod + "."))) { add(s, "module dyna:" + mod + " for " + f); n++; }
        return n;
    };
    let source = false;
    for (const f of files) {
        for (const [s, cv] of covers) if (cv.includes("c:" + f)) add(s, "covers c:" + f);
        add(f, "changed suite");
        if (CORE_RE.test(f)) { every("engine core " + f + " (rule 37)"); continue; }
        if (runnerFiles.includes(f) || EVERY_RE.test(f)) { every("build or runner input " + f); continue; }
        const paths = ancestors(f);
        let read = isSuite.has(f);
        for (const s of suites) {
            const inp = inputs(s);
            if (paths.some((p) => inp.has(p))) { add(s, "reads " + f); if (s !== f) read ||= inp.has(f); }
        }
        const built = ix.byDep.has(f), mod = moduleOf(f);
        if (!C_RE.test(f) && !built) {
            if (mod && f.startsWith("src/modules/")) moduleAdd(mod, f);
            else if (!read && f.startsWith("tests/") && f.split("/").length > 2) for (const s of suites) if (s.startsWith("tests/" + f.split("/")[1] + "/")) add(s, "beside " + f + " (no suite names it)");
            continue;
        }
        if (!built && (!f.startsWith("src/") || UNBUILT_BY_DESIGN.test(f))) continue;
        source = true;
        const group = ix.own.has(f) ? [f] : [f, ...new Set((ix.byDep.get(f) || []).map((o) => ix.model.tus.get(o).src))];
        const some = (m, s) => group.some((g) => m.get(g)?.has(s));
        const startupOnly = !touched && group.some((g) => map.byFileX.get(g)?.size);
        const beyond = (s) => !startupOnly || some(map.byFileX, s) || !some(map.byFile, s);
        const ran = runners(ix, fileNames(ix, f, readText));
        const past = ran.filter(beyond);
        for (const s of past.length ? past : ran) add(s, "executes " + f);
        const view = !touched && group.some((g) => map.byFileX.get(g)?.size) ? map.byFileX : map.byFile;
        for (const g of group) for (const s of view.get(g) || []) if (!recorded.has(s)) add(s, "measured " + f + " (no record)");
        if (ran.length) continue;
        if (mod && moduleAdd(mod, f)) continue;
        let near = runners(ix, callers(ix, ix.own.get(f) || ix.byDep.get(f) || [], readText));
        let how = "runs a caller of ";
        if (!near.length) {
            const ids = new Set();
            for (const [src, objs] of ix.own) if (src !== f && dirOf(src) === dirOf(f)) namesIn(ix, objs, ids);
            near = runners(ix, ids);
            how = "runs the directory of ";
        }
        for (const s of near) add(s, how + f);
        if (!near.length) every("nothing known about " + f);
    }
    if (source) {
        const known = new Set(recorded);
        for (const set of map.byFile.values()) for (const s of set) known.add(s);
        const dirs = new Set([...why.keys()].map(dirOf));
        for (const s of suites) if (!known.has(s) && dirs.has(dirOf(s))) add(s, "never measured");
    }
    return why;
}
