// tools/js/defects.js: the gate's line-level C defect scanner (D01..D51), the port of tools/defects.py (deleted).
// Usage: ./dynajs tools/js/defects.js [root] [--defects-all] [--defects-baseline PATH]
//        [--update-baseline PATH] [--suppress TSV] [--no-suppress] [--emit-tsv] [--gate D04,D28,...] [--baseline-ref REF]
//        exit 1 = an ERROR finding, or a finding absent from the baseline.
//   --gate RULES: any warn finding of RULES outside the TSV baseline fails, and so does a stale row (found < count):
//     the baseline only shrinks, each fix lowers its row in the same patch.
//   --baseline-ref REF (git rev, or file:PATH): a TSV row or count absent from REF's baseline fails, except rows of a
//     rule REF has no row for (the one-time backlog import of a newly gated rule).
// Suppressions: <root>/tools/defects-baseline.tsv (or --suppress), rows file<TAB>rule<TAB>function<TAB>count<TAB>reason;
//   a row hides its findings only while their number is <= count; fewer found = STALE row (shrink it).
//   The header and the per-rule table count unsuppressed findings by their ACTUAL severity.
//   A root with .git scans only files git sees (tracked + untracked, minus .gitignore); --no-git walks everything.
//   --emit-tsv prints unsuppressed findings grouped as TSV rows (reason left empty) to seed a row.
// Output (stdout, exit code, --update-baseline JSON) is byte-identical to the Python original on
// this tree. Deliberate differences, all outside the observable output on real inputs:
//   - regexes use JS (ASCII) \w \b \d \s where Python's are Unicode-aware; a scanned file whose
//     blanked text holds non-ASCII next to an identifier could match differently;
//   - no persistent cache (.obj/codegraph-defects-cache.json): file.stat has millisecond mtimes,
//     so a size+mtime key could serve a stale result; the Python cache is a speed feature only;
//   - single process (no multiprocessing pool); slices count UTF-16 units, not code points.
import { md5Hex } from "dyna:hash";
import { walk, isfile, isdir, exists, join, basename, abspath, relpath, readText, pyStrip, pyRepr, cmpStr } from "./pyshim.js";
import * as file_ from "dyna:file";
import * as sys from "dyna:sys";
import { statOk, writeErr } from "../../tests/lib/sysio.js";
import * as posix from "dyna:posix";

const FUNC_SCAN = /[{}]|\b([A-Za-z_]\w*)\s*\(/g;

export function splitTopArgs(text) {
    const out = [];
    let cur = "", depth = 0;
    for (const ch of text) {
        if (ch === "(" || ch === "[") depth++;
        else if (ch === ")" || ch === "]") depth--;
        if (ch === "," && depth === 0) {
            out.push(pyStrip(cur));
            cur = "";
            continue;
        }
        cur += ch;
    }
    out.push(pyStrip(cur));
    return out;
}

const KEYWORDS = new Set([
    "if", "for", "while", "switch", "return", "sizeof", "case", "do", "else",
    "goto", "typedef", "struct", "enum", "union", "static", "const", "void",
    "int", "char", "unsigned", "signed", "long", "short", "float", "double",
    "volatile", "register", "extern", "inline", "restrict", "_Static_assert",
    "defined", "break", "continue", "default", "_Atomic", "_Bool", "alignas",
    "alignof", "__attribute__", "__typeof__", "typeof", "asm", "__asm__",
    "_Generic", "__inline", "__inline__", "__restrict", "__restrict__",
    "__volatile__", "__extension__", "and", "or", "not",
]);

let nlText = null, nlOffs = null, nlText2 = null, nlOffs2 = null;
function nlIndex(text) {
    if (text === nlText) return nlOffs;
    if (text === nlText2) {
        [nlText, nlOffs, nlText2, nlOffs2] = [nlText2, nlOffs2, nlText, nlOffs];
        return nlOffs;
    }
    const offs = [];
    let i = text.indexOf("\n");
    while (i >= 0) {
        offs.push(i + 1);
        i = text.indexOf("\n", i + 1);
    }
    nlText2 = nlText;
    nlOffs2 = nlOffs;
    nlText = text;
    nlOffs = offs;
    return offs;
}

export function lineOf(text, pos) {
    const offs = nlIndex(text);
    let lo = 0, hi = offs.length;
    while (lo < hi) {
        const mid = (lo + hi) >> 1;
        if (offs[mid] <= pos) lo = mid + 1;
        else hi = mid;
    }
    return lo + 1;
}

const BLANK_TOKEN = /\/\*|\/\/|"|'/g;
const NOT_NL = /[^\n]/g;

let BLANK_ISSUES = [];
export function blankC(src) {
    BLANK_ISSUES = [];
    const n = src.length;
    const out = [];
    let prev = 0, pos = 0;
    for (const m of src.matchAll(BLANK_TOKEN)) {
        if (m.index < pos) continue;
        const start = m.index, tok = m[0];
        let end;
        if (tok === "/*") {
            const j = src.indexOf("*/", start + 2);
            end = j < 0 ? n : j + 2;
            if (j < 0) BLANK_ISSUES.push([start, "block comment"]);
        } else if (tok === "//") {
            const j = src.indexOf("\n", start);
            end = j < 0 ? n : j;
        } else {
            let j = start + 1;
            let closed = false;
            while (j < n) {
                const c = src[j];
                if (c === "\\") {
                    j += src[j + 1] === "\r" && src[j + 2] === "\n" ? 3 : 2;
                    continue;
                }
                if (c === tok) {
                    j += 1;
                    closed = true;
                    break;
                }
                if (c === "\n") break;
                j += 1;
            }
            end = j;
            if (!closed) BLANK_ISSUES.push([start, "literal"]);
        }
        out.push(src.slice(prev, start));
        out.push(src.slice(start, end).replace(NOT_NL, " "));
        prev = end;
        pos = end;
    }
    out.push(src.slice(prev));
    return out.join("");
}

const WS_RUN = /[\s\x1c-\x1f\x85]+/g;
const RE_STATIC = /\bstatic\b/;
const RE_INLINE = /\binline\b/;

const PP_LINE = /^[ \t]*#(?:[^\n]*\\[ \t\r]*\n)*[^\n]*/gm;
const PP_COND = /^[ \t]*#[ \t]*(if|ifdef|ifndef|elif|elifdef|elifndef|else|endif)\b[ \t]*([^\n]*)/;

function loneBraces(text, from, to, kill) {
    const open = [];
    for (let i = from; i < to; i++) {
        if ((text[i] !== "{" && text[i] !== "}") || kill.has(i)) continue;
        if (text[i] === "{") open.push(i);
        else if (open.length) open.pop();
        else kill.add(i);
    }
    for (const i of open) kill.add(i);
}

export function structView(blank, raw) {
    const kill = new Set(), spans = [];
    for (const m of raw.matchAll(/\bextern[ \t]*"C(?:\+\+)?"\s*\{/g)) if (blank.startsWith("extern", m.index)) kill.add(m.index + m[0].length - 1);
    const stack = [];
    const close = (g, end) => {
        if (g.from < 0) return;
        if (g.dead) loneBraces(blank, g.from, end, kill);
        else if (g.primary === null) g.primary = true;
        else loneBraces(blank, g.from, end, kill);
    };
    for (const m of blank.matchAll(PP_LINE)) {
        const end = m.index + m[0].length;
        spans.push([m.index, end]);
        loneBraces(blank, m.index, end, kill);
        const c = PP_COND.exec(m[0]);
        if (!c) continue;
        const dead = /^0\b/.test(c[2]);
        if (c[1].startsWith("if")) stack.push({ from: end, dead, primary: null });
        else if (stack.length) {
            const g = stack[stack.length - 1];
            close(g, m.index);
            if (c[1] === "endif") stack.pop();
            else { g.from = end; g.dead = dead; }
        }
    }
    const out = blank.split("");
    for (const i of kill) out[i] = " ";
    for (const [x, y] of spans) for (let i = x; i < y; i++) if (out[i] === "#") { out[i] = "\x01"; break; }
    return { text: out.join(""), spans };
}

const SIG_ATTR = /^(?:__attribute__|__attribute|__asm__|__asm|asm|__declspec|__typeof__|noexcept|__THROW|__wur|[A-Z_][A-Z0-9_]{2,})\b/;

function bodyOpen(view, j, params) {
    const n = view.length;
    const ws = (k) => {
        for (;;) {
            while (k < n && " \t\r\n\f\v".includes(view[k])) k++;
            if (view[k] !== "\x01") return k;
            while (k < n && !(view[k] === "\n" && !/\\[ \t\r]*$/.test(view.slice(Math.max(0, k - 8), k)))) k++;
        }
    };
    const group = (k, o, c) => {
        let d = 0;
        for (; k < n; k++) {
            if (view[k] === o) d++;
            else if (view[k] === c && --d === 0) return k + 1;
        }
        return n;
    };
    let k = ws(j + 1);
    if (view[k] === ")") {
        k = ws(k + 1);
        while (view[k] === "(" || view[k] === "[") k = ws(group(k, view[k], view[k] === "(" ? ")" : "]"));
    }
    let last = j;
    for (;;) {
        if (view[k] === "{") return k;
        const a = SIG_ATTR.exec(view.slice(k, k + 80));
        if (!a || (/^[A-Z]|^_[A-Z]/.test(a[0]) && a[0] !== "__THROW" && view.slice(last, k).includes("\n"))) break;
        last = k + a[0].length - 1;
        k = ws(k + a[0].length);
        if (view[k] === "(") k = ws(group(k, "(", ")"));
    }
    if (!/^\s*[A-Za-z_]\w*(?:\s*,\s*[A-Za-z_]\w*)*\s*$/.test(params) || /^\s*void\s*$/.test(params)) return -1;
    const kr = /^(?:\s*(?:register\s+)?[A-Za-z_]\w*[\w \t\r\n*,\[\]]*;)+\s*\{/.exec(view.slice(k, k + 2000));
    return kr ? k + kr[0].length - 1 : -1;
}

function declStart(view, at) {
    let k = at - 1;
    while (k >= 0 && !";{}\x01".includes(view[k])) k--;
    if (view[k] === "\x01") {
        while (k < at && !(view[k] === "\n" && !/\\[ \t\r]*$/.test(view.slice(Math.max(0, k - 8), k)))) k++;
    }
    return k + 1;
}

export function findFunctions(blank, raw) {
    const view = structView(blank, raw).text;
    const n = view.length, res = [];
    let i = 0, depth = 0;
    for (;;) {
        FUNC_SCAN.lastIndex = i;
        const mm = FUNC_SCAN.exec(view);
        if (!mm) break;
        i = mm.index;
        const ch = view[i];
        if (ch === "{") {
            depth++;
            i++;
            continue;
        }
        if (ch === "}") {
            depth = Math.max(0, depth - 1);
            i++;
            continue;
        }
        const mEnd = mm.index + mm[0].length;
        if (depth === 0) {
            const name = mm[1];
            if (!KEYWORDS.has(name)) {
                let pd = 0, j = mEnd - 1;
                while (j < n) {
                    const c = view[j];
                    if (c === "(") pd++;
                    else if (c === ")") {
                        pd--;
                        if (pd === 0) break;
                    }
                    j++;
                }
                const k = bodyOpen(view, j, view.slice(mEnd, j));
                if (k >= 0) {
                    let bd = 0, e = k;
                    while (e < n) {
                        const c = view[e];
                        if (c === "{") bd++;
                        else if (c === "}") {
                            bd--;
                            if (bd === 0) break;
                        }
                        e++;
                    }
                    const ss = raw.lastIndexOf("\n", i - 1) + 1;
                    const sig = pyStrip(raw.slice(ss, k)).replace(WS_RUN, " ").slice(0, 400);
                    const quals = view.slice(declStart(view, i), i) + " " + sig;
                    res.push([name, sig, lineOf(blank, i), lineOf(blank, e),
                        RE_STATIC.test(quals) ? 1 : 0, RE_INLINE.test(quals) ? 1 : 0,
                        blank.slice(k, e + 1), k]);
                    i = e + 1;
                    continue;
                }
            }
        }
        i = mEnd;
    }
    return res;
}

const DEFECT_SKIP_DIRS = new Set([".git", ".obj", "node_modules", "third_party", "test262",
    ".swarm", ".prepush", ".agent-work", "pgo-data", "__pycache__",
    "scratch", "tmp_audit", ".commandcode", ".zcode", "docker", ".ws"]);

const ERRCONV_CALL = /\b(JS_To[A-Z]\w*|dyn_path_borrow)\s*\(/g;

class PyKeyError extends Error {
    constructor(key) {
        super("KeyError");
        this.pyRepr = "KeyError(" + pyRepr(key) + ")";
    }
}

class Defect {
    constructor(check, sev, file, line, code, msg) {
        this.check = check;
        this.sev = sev;
        this.file = file;
        this.line = line;
        this.code = code;
        this.msg = msg;
        this.fn = null;
    }
    key() {
        return this.check + "|" + this.file + "|" + md5Hex(pyStrip(this.code)).slice(0, 10);
    }
    fmt(root) {
        const p = this.file.startsWith(root) ? relpath(this.file, root) : this.file;
        return this.sev.padEnd(5) + " " + this.check.padEnd(38) + " " + p + ":" + this.line + "  " + this.msg;
    }
}

const DEFECT_META = [];
function check(cid, sev, title, fn) {
    DEFECT_META.push([cid, sev, title, fn]);
}

function fnParams(sig) {
    const i = sig.indexOf("(");
    if (i < 0) return new Set();
    const body = sig.slice(i + 1, sig.slice(i).includes(")") ? sig.lastIndexOf(")") : sig.length);
    const names = new Set();
    for (let tok of body.split(",")) {
        tok = pyStrip(tok);
        if (!tok || tok === "void" || tok === "...") continue;
        if (tok.includes("=")) tok = pyStrip(tok.split("=")[0]);
        const parts = tok.replaceAll("*", " * ").split(/[\s\x1c-\x1f\x85]+/).filter((x) => x);
        if (parts.length) names.add(pyStrip(parts[parts.length - 1], "[]0123456789 "));
    }
    return names;
}

const DEFECT_ROOT_DIRS = ["src", "tests", "bench", "examples", "tools"];
const DEFECT_ROOT_FILES = [];

let GIT_VISIBLE;
function gitVisible(root) {
    if (GIT_VISIBLE !== undefined && GIT_VISIBLE.root === root) return GIT_VISIBLE.set;
    let set = null;
    if (!NO_GIT && exists(join(root, ".git"))) {
        const g = sys.exec("git", ["-C", root, "ls-files", "-co", "--exclude-standard", "-z"], { stderr: "inherit", maxBuffer: 1 << 30 });
        if (g.code === 0) set = new Set(String(g.stdout).split("\0").filter(Boolean));
    }
    GIT_VISIBLE = { root, set };
    return set;
}
let NO_GIT = false;

function* scanFiles(root) {
    const vis = gitVisible(root);
    for (const p of scanFilesAll(root)) if (!vis || vis.has(p.slice(root.length + 1))) yield p;
}

function* scanFilesAll(root) {
    for (const fn of DEFECT_ROOT_FILES) if (isfile(join(root, fn))) yield join(root, fn);
    for (const top of DEFECT_ROOT_DIRS) {
        for (const [dirpath, dirnames, filenames] of walk(join(root, top))) {
            const keep = dirnames.filter((d) => !DEFECT_SKIP_DIRS.has(d)).sort(cmpStr);
            dirnames.splice(0, dirnames.length, ...keep);
            for (const fn of [...filenames].sort(cmpStr))
                if (fn.endsWith(".c") || fn.endsWith(".h") || fn.endsWith(".inc")) yield join(dirpath, fn);
        }
    }
}

const INCLUDE_RE = /#include\s+"([^"]+)"/g;
const INCLUDE_ANY = /^[ \t]*#[ \t]*include[ \t]*["<]([^">\n]+)[">]/gm;

function deadRanges(blank) {
    const out = [], stack = [];
    for (const m of blank.matchAll(PP_LINE)) {
        const c = PP_COND.exec(m[0]);
        if (!c) continue;
        if (c[1].startsWith("if")) stack.push({ from: /^if$/.test(c[1]) && /^0\b/.test(c[2]) ? m.index : -1 });
        else if (stack.length) {
            const g = stack[stack.length - 1];
            if (g.from >= 0) { out.push([g.from, m.index]); g.from = -1; }
            if (c[1] === "endif") stack.pop();
        }
    }
    return out;
}

function includesIn(raw, blank) {
    const dead = deadRanges(blank), out = [];
    for (const m of raw.matchAll(INCLUDE_ANY)) {
        const at = m.index + m[0].indexOf("#");
        if (blank[at] !== "#" || dead.some(([a, b]) => a <= at && at < b)) continue;
        out.push(m[1]);
    }
    return out;
}

const MAX_FILE = 8 * 1024 * 1024;
const unscanned = (path, line, why) => new Defect("D00", "error", path, line, why, why + ": the rules did not see this code");
check("D00-integrity", "error", "a file the scanner could not read or parse whole (unreadable, over 8 MB, unterminated comment or literal, unbalanced braces)", () => {});
function integrity(path, raw, blank, issues, out) {
    const dead = deadRanges(blank);
    for (const [at, what] of issues) {
        if (what === "literal") {
            let s = raw.lastIndexOf("\n", at) + 1;
            while (s > 1 && /\\\r?\n$/.test(raw.slice(Math.max(0, s - 3), s))) s = raw.lastIndexOf("\n", s - 2) + 1;
            if (/^[ \t]*#/.test(raw.slice(s, s + 80)) || dead.some(([a, b]) => a <= at && at < b)) continue;
        }
        out.push(unscanned(path, lineOf(raw, at), "unterminated " + what));
    }
    const view = structView(blank, raw).text;
    let depth = 0, open = 0, linkage = 0;
    for (const m of raw.matchAll(/\bextern[ \t]*"C(?:\+\+)?"\s*\{/g)) if (blank.startsWith("extern", m.index)) linkage++;
    for (const m of view.matchAll(/[{}]/g)) {
        if (m[0] === "{") { if (!depth++) open = m.index; }
        else if (--depth < 0 && linkage-- > 0) depth = 0;
        else if (depth < 0) { out.push(unscanned(path, lineOf(raw, m.index), "closing brace without an opening one")); depth = 0; }
    }
    if (depth) out.push(unscanned(path, lineOf(raw, open), "brace never closed"));
}
let FILE_TEXT = "";
function jumpsAlways(text) {
    let t = text.replace(/\\\r?\n/g, " ").trim();
    const wrapped = /^do\s*(\{[\s\S]*\})\s*while\s*\(\s*0\s*\)\s*;?$/.exec(t);
    t = wrapped ? wrapped[1] : t[0] === "{" ? t : "{" + t + ";}";
    const block = parseStmts(t).list[0];
    const last = block && block.list && block.list.filter((x) => x.k || (x.text || "").trim() !== ";").pop();
    return !!last && (last.k === "return" || last.k === "goto");
}
let PROJECT_JUMPS = new Set(), FILE_JUMPS = new Set();
let PROJECT_GOTOS = new Map(), FILE_GOTOS = new Map();
function gotoMacros(blank, out) {
    const defs = [...blank.matchAll(/^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)(\(([^()]*)\))?((?:[^\n]*\\[ \t\r]*\n)*[^\n]*)/gm)];
    for (let grew = true; grew;) {
        grew = false;
        for (const [, name, paren, params, body] of defs) {
            const names = paren ? params.split(",").map((p) => p.trim()) : [];
            const old = out.get(name), cur = { labels: new Set(old && old.labels), at: new Set(old && old.at) };
            const add = (label) => { const i = names.indexOf(label); if (i >= 0) cur.at.add(i); else cur.labels.add(label); };
            for (const g of body.matchAll(/\bgoto\s+([A-Za-z_]\w*)/g)) add(g[1]);
            for (const label of macroTargets(body, out, name)) add(label);
            if (cur.labels.size + cur.at.size > (old ? old.labels.size + old.at.size : 0)) { out.set(name, cur); grew = true; }
        }
    }
    return out;
}
function macroTargets(text, macros, self) {
    const out = [];
    if (!macros.size) return out;
    for (const m of text.matchAll(/\b[A-Za-z_]\w*\b/g)) {
        const g = m[0] === self ? null : macros.get(m[0]);
        if (!g) continue;
        out.push(...g.labels);
        const open = text.indexOf("(", m.index) + 1;
        if (!g.at.size || !open) continue;
        const args = splitTopArgs(text.slice(open, closeParen(text, open) - 1));
        for (const i of g.at) if (args[i]) out.push(args[i].trim());
    }
    return out;
}
const gotoTargets = (text) => macroTargets(text, FILE_GOTOS);
function jumpMacros(blank, out) {
    const defs = [...blank.matchAll(/^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)\(([^()]*)\)((?:[^\n]*\\[ \t\r]*\n)*[^\n]*)/gm)].map((m) => [m[1], m[3].replace(/__attribute__\s*\(\([^()]*\)\)/g, " ")]);
    for (const [name, body] of defs)
        if (/\b(?:return|goto)\b/.test(body) && jumpsAlways(body)) out.add(name);
    for (let grew = true; grew;) {
        grew = false;
        for (const [name, body] of defs) {
            const one = /^\s*([A-Za-z_]\w*)\s*\([^;{}]*\)\s*;?\s*$/.exec(body.replace(/\\\r?\n/g, " "));
            if (!out.has(name) && one && out.has(one[1])) { out.add(name); grew = true; }
        }
    }
    return out;
}

function fileDefects(path) {
    let raw;
    try {
        raw = readText(path, "utf8-replace");
    } catch (e) {
        return [[], [unscanned(path, 0, "unreadable file")]];
    }
    if (raw.length > MAX_FILE) return [[], [unscanned(path, 0, "file over 8 MB")]];
    STMT_CACHE.clear();
    DECL_CACHE.clear();
    PTR_CACHE.clear();
    const blank = blankC(raw);
    const issues = BLANK_ISSUES;
    FILE_TEXT = blank;
    FILE_JUMPS = jumpMacros(blank, new Set(PROJECT_JUMPS));
    FILE_GOTOS = gotoMacros(blank, new Map(PROJECT_GOTOS));
    const fns = findFunctions(blank, raw);
    const out = [];
    integrity(path, raw, blank, issues, out);
    for (const [cid, , , fn] of DEFECT_META) {
        if (cid === "D18-inc-include" || cid === "D19-build-coverage") continue;
        const start = out.length;
        try {
            fn(path, raw, blank, fns, out);
        } catch (ex) {
            out.push(new Defect(cid.split("-")[0], "error", path, 0, "<scanner>", "check crashed: " + (ex.pyRepr || String(ex))));
        }
        runStages(cid.split("-")[0], out, start);
    }
    for (const d of out) {
        if (d.fn) continue;
        const f = fns.find((x) => x[2] <= d.line && d.line <= x[3]);
        d.fn = f ? f[0] : "-";
    }
    return [includesIn(raw, blank), out];
}

const STAGES = new Map();
const STAGE_TRACE = !!sys.getEnv("DEFECT_STAGE_TRACE");
const STAGE_STATS = new Map();
function stage(id, name, drop) {
    if (!STAGES.has(id)) STAGES.set(id, []);
    STAGES.get(id).push([name, drop]);
}
function stageStats(id) {
    let s = STAGE_STATS.get(id);
    if (!s) {
        s = { raw: 0, after: (STAGES.get(id) || []).map(() => 0) };
        STAGE_STATS.set(id, s);
    }
    return s;
}
function runStages(id, out, start) {
    const st = STAGES.get(id);
    if (!st || out.length === start) return;
    let cur = out.splice(start);
    const s = stageStats(id);
    s.raw += cur.length;
    for (let i = 0; i < st.length; i++) {
        const drop = st[i][1];
        cur = cur.filter((d) => {
            const gone = !!(d.ctx && drop(d.ctx));
            if (gone && STAGE_TRACE) writeErr("DROP " + id + " " + st[i][0] + " " + d.file + ":" + d.line + "\n");
            return !gone;
        });
        s.after[i] += cur.length;
    }
    for (const d of cur) {
        d.ctx = null;
        out.push(d);
    }
}
function emit(out, d, ctx) {
    d.ctx = ctx;
    out.push(d);
}

function bodyRaw(raw, off, body) {
    return raw.slice(off, off + body.length);
}

function lineAround(raw, s, e) {
    const a = raw.lastIndexOf("\n", s - 1) + 1;
    const b = raw.indexOf("\n", e);
    return raw.slice(a, b < 0 ? raw.length - 1 : b);
}

function closeParen(body, from) {
    let d = 1, j = from;
    while (j < body.length && d) {
        const c = body[j];
        if (c === "(") d++;
        else if (c === ")") d--;
        j++;
    }
    return j;
}

const reCache = new Map();
function R(src, flags = "g") {
    const k = flags + "\u0000" + src;
    let r = reCache.get(k);
    if (!r) {
        r = new RegExp(src, flags);
        reCache.set(k, r);
    }
    r.lastIndex = 0;
    return r;
}
function count(src, s) {
    let n = 0;
    const r = R(src);
    while (r.exec(s)) n++;
    return n;
}

check("D01-c23-octal", "error", "C23 0o octal literal (breaks gcc/clang -std=gnu17; audit C16)", (path, raw, blank, fns, out) => {
    for (const m of blank.matchAll(/\b0[oO][0-7]+\w*/g)) {
        const ln = lineOf(blank, m.index);
        out.push(new Defect("D01", "error", path, ln, lineAround(raw, m.index, m.index + m[0].length),
            "0o literal: Apple clang accepts, gcc/Debian-clang reject in gnu17; use 0-prefixed octal"));
    }
});

const TESTS_DIR = /\/tests?\//;
const NATIVE_SRC = /(?:\/(?:modules|core)\/.*|dyna?-[a-z0-9-]+)(?:\.inc)?\.c$/;
let SCAN_ROOT = "";
const relp = (p) => (SCAN_ROOT && p.startsWith(SCAN_ROOT + "/") ? p.slice(SCAN_ROOT.length) : p);
const BANNED = "strcpy|stpcpy|wcscpy|wcpcpy|strcat|wcscat|sprintf|vsprintf|gets|getwd|mktemp|tmpnam|tempnam";
check("D02-banned-fn", "error", "unbounded string/temp functions (strcpy, sprintf, gets, tmpnam...)", (path, raw, blank, fns, out) => {
    const sev = TESTS_DIR.test(relp(path)) ? "info" : "error";
    const use = R("(?<![\\w.>])(?:__builtin_(?:__)?)?(" + BANNED + ")(?:\\s*\\)?\\s*\\(|(?<=(?<![=!<>])=\\s*&?\\s*(?:__builtin_)?\\w+)(?=\\s*[;,]))", "g");
    for (const m of blank.matchAll(use)) {
        const line = blank.slice(blank.lastIndexOf("\n", m.index) + 1, m.index);
        if (!/^\s*#/.test(line) && !fns.some((f) => m.index >= f[7] && m.index < f[7] + f[6].length)) {
            const head = blank.slice(Math.max(blank.lastIndexOf(";", m.index), blank.lastIndexOf("}", m.index), blank.lastIndexOf("{", m.index), blank.lastIndexOf("\n", m.index) - 120) + 1, m.index);
            if (/[A-Za-z_]\w*[\s*]+\(?\s*$/.test(head) && !/\breturn\b|=/.test(head)) continue;
        }
        const ln = lineOf(blank, m.index);
        out.push(new Defect("D02", sev, path, ln, lineAround(raw, m.index, m.index + m[0].length),
            m[1] + "(): unbounded; use the bounded form"));
    }
});

const D03_CALL = /(?<![\w.>])(?:__builtin_)?(?:js_realloc(?:2|_rt)?|realloc|reallocarray)\s*\(/g;
check("D03-realloc-self", "warn", "p = realloc(p,...) clobbers the only pointer on failure", (path, raw, blank, fns, out) => {
    const spans = fns.map((f) => [f[1], f[6], f[7]]);
    for (const m of blank.matchAll(/^[ \t]*#[ \t]*define[ \t]+\w+\(([^()]*)\)((?:[^\n]*\\[ \t\r]*\n)*[^\n]*)/gm)) spans.push(["", m[2], m.index + m[0].length - m[2].length]);
    for (const [sig, body, off] of spans) {
        for (const m of body.matchAll(D03_CALL)) {
            const open = m.index + m[0].length;
            const args = splitTopArgs(body.slice(open, closeParen(body, open) - 1));
            const old = unwrap(args[/js_realloc/.test(m[0]) ? 1 : 0] || "").replace(/\s+/g, "");
            if (!/^\**[A-Za-z_]\w*(?:(?:->|\.)\w+|\[[^\[\]]*\])*$/.test(old.replace(/\[[^\[\]]*(?:\[[^\[\]]*\])?[^\[\]]*\]/g, "[0]"))) continue;
            const from = Math.max(body.lastIndexOf(";", m.index), body.lastIndexOf("{", m.index), body.lastIndexOf("}", m.index), 0);
            const head = body.slice(from, m.index);
            let at = -1, lv = null;
            for (const a of head.matchAll(/(?<![=!<>+\-*/%&|^])=(?!=)/g)) {
                let k = a.index, depth = 0;
                while (--k >= 0) {
                    const c = head[k];
                    if (c === "]" || c === ")") depth++;
                    else if (c === "[" || c === "(") { if (!depth) break; depth--; }
                    else if (!depth && /[;{},=?:&|]/.test(c)) break;
                }
                let text = head.slice(k + 1, a.index).trim();
                const decl = /^[A-Za-z_]\w*(?:\s+[A-Za-z_]\w*)*(?:\s*\*+\s*|\s+)(?=[A-Za-z_(])/.exec(text);
                if (decl && !/^(?:return|else|do)\b/.test(text)) text = decl[0].replace(/[^*]/g, "") + text.slice(decl[0].length);
                for (;;) {
                    const kw = /^(?:else|do)\b\s*|^(?:case\b[^:]*|default|[A-Za-z_]\w*)\s*:(?!:)\s*/.exec(text);
                    const ctl = !kw && /^(?:if|while|for|switch)\s*\(/.exec(text);
                    if (!kw && !ctl) break;
                    text = text.slice(kw ? kw[0].length : closeParen(text, ctl[0].length)).trim();
                }
                text = text.replace(/^\(([^()]*)\)$/, "$1").replace(/\s+/g, "");
                const same = text === old;
                if (same) { lv = old; at = from + a.index - 1; break; }
            }
            if (lv === null) continue;
            while (at > 0 && /\s/.test(body[at])) at--;
            while (at > 0 && /[\w\].>*-]/.test(body[at - 1])) at--;
            const end = body.indexOf(";", open);
            emit(out, new Defect("D03", "warn", path, lineOf(blank, off + at),
                bodyRaw(raw, off + at, body.slice(at, open)),
                "realloc into the same variable: on failure the block leaks (allocator shims where the caller keeps its own pointer are the accepted exception)"),
                { lv, params: fnParams(sig), head: body.slice(0, at), rest: end < 0 ? "" : body.slice(end + 1, end + 1 + 400) });
        }
    }
});
stage("D03", "old-pointer-saved", (c) => {
    const q = reEscape(c.lv);
    const back = R("if\\s*\\(\\s*(?:!\\s*" + q + "|" + q + "\\s*==\\s*NULL)\\s*\\)\\s*\\{?\\s*" + q + "\\s*=\\s*([\\w.>-]+)\\s*;", "").exec(c.rest);
    if (back && R("(?<![\\w.>])" + q + "\\s*=\\s*" + reEscape(back[1]) + "\\s*;", "").test(c.head)) return true;
    const save = [...c.head.matchAll(R("(?<![\\w.>])(\\w+)\\s*=\\s*" + q + "\\s*;", "g"))].pop();
    return !!save && R("(?<![\\w.>])" + q + "\\s*=\\s*" + save[1] + "\\b|\\bfree\\s*\\(\\s*" + save[1] + "\\s*\\)", "").test(c.rest);
});
stage("D03", "allocator-shim", (c) => /^[A-Za-z_]\w*$/.test(c.lv) && c.params.has(c.lv));
stage("D03", "fails-hard", (c) => {
    const q = reEscape(c.lv).replace(/->/g, "\\s*->\\s*").replace(/\\\./g, "\\s*\\.\\s*");
    for (const m of c.rest.matchAll(R("\\bif\\s*\\(", "g"))) {
        const ce = closeParen(c.rest, m.index + m[0].length);
        if (R("!\\s*" + q + "(?![\\w\\[.>-])", "").test(c.rest.slice(m.index, ce))
            && /^\s*\{?\s*(?:exit|_exit|abort|\w+_fail|\w*fatal)\s*\(/.test(c.rest.slice(ce))) return true;
    }
    return false;
});

function stmtPrefixBare(body, at) {
    let p = body.slice(Math.max(body.lastIndexOf(";", at - 1), body.lastIndexOf("{", at - 1), body.lastIndexOf("}", at - 1)) + 1, at);
    for (;;) {
        p = p.replace(/^\s+/, "");
        const kw = /^(?:else|do)\b|^(?:case\b[^:]*|default|[A-Za-z_]\w*)\s*:(?!:)/.exec(p);
        if (kw) { p = p.slice(kw[0].length); continue; }
        const ctl = /^(?:if|while|for|switch)\s*\(/.exec(p);
        if (!ctl) break;
        const j = closeParen(p, ctl[0].length);
        if (j > p.length) return false;
        p = p.slice(j);
    }
    return /^(?:\(\s*void\s*\)\s*)?$/.test(p);
}

function discarded(body, start, end) {
    let after = end;
    while (/\s/.test(body[after] || "")) after++;
    const next = body[after];
    let depth = 0, k = start, semi = false;
    while (--k >= 0) {
        const c = body[k];
        if (c === ")" || c === "]") depth++;
        else if (c === "(" || c === "[") { if (!depth) break; depth--; }
        else if (!depth && (c === "{" || c === "}")) { k = -1; break; }
        else if (!depth && c === ";") semi = true;
    }
    if (semi && !/\bfor\s*$/.test(body.slice(Math.max(0, k - 12), k))) k = -1;
    if (k < 0) {
        if (next !== ";" && next !== "," && next !== ":") return false;
        if (stmtPrefixBare(body, start)) return next !== ":";
        const from = Math.max(body.lastIndexOf(";", start - 1), body.lastIndexOf("{", start - 1), body.lastIndexOf("}", start - 1)) + 1;
        const stmt = body.slice(from, start);
        if (/(?<![=!<>])=(?!=)|\breturn\b/.test(stmt)) return false;
        return /[,?:]\s*(?:\(\s*void\s*\)\s*)?$/.test(stmt);
    }
    if (body[k] !== "(") return false;
    const word = /([A-Za-z_]\w*)?\s*$/.exec(body.slice(Math.max(0, k - 60), k))[1];
    if (word === "for") {
        const head = body.slice(k + 1, start);
        return topParts(head, ";").length === 3 && /^[\s\S]*(?:;|,)\s*$/.test(head) && (next === ")" || next === ",");
    }
    if (word && word !== "return") return false;
    if (/[\]\)]\s*$/.test(body.slice(Math.max(0, k - 60), k)) && !/\(\s*void\s*\)\s*$/.test(body.slice(Math.max(0, k - 60), k))) return false;
    if (next === ",") return true;
    return next === ")" && !word && discarded(body, k, closeParen(body, k + 1));
}
check("D04-ignored-errconv", "warn", "error-convention call as a bare statement (JS_To* returns -1; audit S11)", (path, raw, blank, fns, out) => {
    const wrappers = [];
    for (const m of blank.matchAll(/^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)\([^()]*\)[ \t]*(?:\\\r?\n[ \t]*)*\(?\s*(?:JS_To[A-Z]\w*|dyn_path_borrow)\s*\([^\n]*\)[ \t]*\)?[ \t]*$/gm)) wrappers.push(m[1]);
    const calls = wrappers.length ? R("(?<![\\w.>])(JS_To[A-Z]\\w*|dyn_path_borrow|" + wrappers.join("|") + ")\\s*\\(", "g") : ERRCONV_CALL;
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(calls)) {
            const close = closeParen(body, m.index + m[0].length);
            if (discarded(body, m.index, close)) {
                emit(out, new Defect("D04", "warn", path, lineOf(blank, off + m.index),
                    bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 60)),
                    "return value ignored: -1 leaves a stale out-param under a pending exception"),
                    { fn: m[1], args: splitTopArgs(body.slice(m.index + m[0].length, close - 1)), head: body.slice(0, m.index), file: blank });
            }
        }
    }
});

function d04Guarded(head, v) {
    const q = reEscape(v);
    const test = "(?:JS_IsNumber\\s*\\(\\s*" + q + "\\s*\\)|JS_IsBool\\s*\\(\\s*" + q + "\\s*\\)|JS_TAG_IS_FLOAT64\\s*\\(\\s*JS_VALUE_GET_(?:NORM_)?TAG\\s*\\(\\s*" + q + "\\s*\\)\\s*\\)|JS_VALUE_GET_(?:NORM_)?TAG\\s*\\(\\s*" + q + "\\s*\\)\\s*==\\s*JS_TAG_(?:INT|FLOAT64|BOOL))";
    const h = head.slice(-800);
    if (R("(?:!\\s*" + test + "\\s*\\|\\||(?<![!\\w])" + test + "\\s*&&)\\s*\\(*\\s*$", "").test(h)) return true;
    let best = false;
    for (const m of h.matchAll(R("(!\\s*)?" + test, "g"))) {
        const after = h.slice(m.index + m[0].length);
        if (R("\\b" + q + "\\s*=(?!=)", "").test(after)) continue;
        if (m[1]) {
            const cond = h.slice(Math.max(0, h.lastIndexOf("if", m.index)), m.index);
            if (!/\bif\s*\([^;{]*$/.test(cond)) continue;
            const j = closeParen(h, h.indexOf("(", h.lastIndexOf("if", m.index)) + 1);
            best = /^\s*(?:\{[^}]*|[^;{]*)\b(?:return|goto|break|continue|JS_Throw\w*)\b/.test(h.slice(j)) || best;
        } else if (!/^\s*\|\|/.test(after)) {
            best = !/\belse\b/.test(after) || best;
        }
    }
    return best;
}
stage("D04", "known-number", (c) => {
    const v = (c.args[c.args.length - 1] || "").trim();
    return /^[\w.\->\[\]]+$/.test(v) && d04Guarded(c.head, v);
});
stage("D04", "closure-data", (c) => {
    const m = /^(?:func_)?data\s*\[\s*(\w+)\s*\]$/.exec((c.args[c.args.length - 1] || "").trim());
    return !!m && R("\\b\\w+\\s*\\[\\s*" + m[1] + "\\s*\\]\\s*=\\s*(?:\\(JSValueConst\\)\\s*)?JS_New(?:Int32|Uint32|Int64|Float64)\\s*\\(", "").test(c.file);
});
stage("D04", "numeric-origin", (c) => {
    const v = (c.args[c.args.length - 1] || "").replace(/\s+/g, "");
    if (/(?:->|\.)u\.(?:value|num\.val)$/.test(v)) return true;
    if (!/^\w+$/.test(v)) return false;
    const as = [...c.head.matchAll(R("\\b" + v + "\\s*=(?!=)\\s*([^;]+);", "g"))];
    return as.length > 0 && /^(?:JS_ToNumeric(?:Free)?|JS_New(?:Int32|Uint32|Int64|Float64|Number))\s*\(/.test(as[as.length - 1][1]);
});

function stmtKids(x) {
    return x.list || [x.a, x.b, x.body].filter(Boolean);
}
function andAtoms(c) {
    const out = [];
    let d = 0, from = 0;
    for (let i = 0; i < c.length; i++) {
        if (c[i] === "(" || c[i] === "[") d++;
        else if (c[i] === ")" || c[i] === "]") d--;
        else if (!d && c[i] === "|" && c[i + 1] === "|") return [];
        else if (!d && c[i] === "&" && c[i + 1] === "&") { out.push(c.slice(from, i)); from = i + 2; i++; }
    }
    out.push(c.slice(from));
    return out.map((x) => x.trim());
}
function guardRegions(body) {
    const out = [];
    const walk = (x) => {
        if (x.k === "if") out.push({ from: x.a.at, to: x.a.end, atoms: andAtoms(x.c), cat: x.cat, c: x.c });
        else if ((x.k === "for" || x.k === "while") && x.body) {
            const p = x.k === "for" ? x.c.split(";") : null;
            out.push({ from: x.body.at, to: x.end, atoms: andAtoms((p && p.length === 3 ? p[1] : x.c).trim()), cat: x.cat, c: x.c });
        }
        for (const y of stmtKids(x)) walk(y);
    };
    walk(parseStmts(body));
    return out;
}
const squeeze = (x) => x.replace(/\s+/g, "");
function accGuarded(c) {
    const { body, acc, size, at } = c;
    const sz = squeeze(size), tail = "-" + acc;
    if (!sz.endsWith(tail)) return false;
    const cap = reEsc(sz.slice(0, -tail.length)), a = reEsc(acc);
    const atom = R("^" + a + "(?:\\+\\d+)?<=?" + cap + "$", "");
    const regs = guardRegions(body), guards = regs.filter((r) => r.atoms.some((x) => atom.test(squeeze(x))));
    const inside = (p) => guards.some((r) => p >= r.from && p < r.to);
    if (!inside(at)) return false;
    const grown = R("(?<![\\w.>])" + a + "\\s*(?:(?:[-+*/%|&^]|<<|>>)?=(?!=)|\\+\\+|--)|(?:\\+\\+|--|(?<!&)&)\\s*" + a + "(?!\\w)", "");
    for (const m of body.matchAll(R("(?<![\\w.>])" + a + "(?!\\w)", "g"))) {
        const p = m.index;
        const after = body.slice(p + acc.length, p + acc.length + 40), before = body.slice(Math.max(0, p - 40), p);
        const cond = regs.find((r) => p >= r.cat && p < r.cat + r.c.length);
        if (cond) {
            if (/^\s*(?:\+\s*\d+\s*)?(?:<=?(?!<)|>=?(?!>)|==|!=)/.test(after) || /(?:[^<]<=?|[^->]>=?|==|!=|!)\s*$/.test(before)) continue;
        }
        const start = Math.max(body.lastIndexOf(";", p), body.lastIndexOf("{", p), body.lastIndexOf("}", p)) + 1;
        const held = guards.filter((r) => p >= r.from && p < r.to);
        if (held.length && held.some((r) => !grown.test(body.slice(r.from, Math.max(r.from, start))))) continue;
        if (/^\s*=(?!=)/.test(after)) continue;
        if (/(?:size_t|int|unsigned|ssize_t|uint\d+_t|long)\s+(?:[^;{}]*,\s*)?$/.test(before)) continue;
        return false;
    }
    return true;
}
function formatBounded(c) {
    const { rawArgs, body } = c;
    if (rawArgs.length < 3) return false;
    const dest = squeeze(rawArgs[0]), size = squeeze(rawArgs[1]), fmt = rawArgs[2].trim();
    let room = /^\d+$/.test(size) ? +size : 0;
    const so = /^sizeof\(?(\w+)\)?$/.exec(size);
    if (so && dest === so[1]) {
        const dm = R("\\bchar\\s+(?:[^;()]*,\\s*)?" + so[1] + "\\s*\\[\\s*(\\d+)\\s*\\]", "").exec(body);
        if (dm) room = +dm[1];
    }
    if (!room || !/^"(?:[^"\\]|\\.)*"$/.test(fmt)) return false;
    let need = 1, arg = 3;
    const text = fmt.slice(1, -1);
    const re = /\\(?:x[0-9a-fA-F]{2}|[0-7]{1,3}|.)|%%|%0?(\d{0,2})(hh|h|ll|l|z)?([cdiuxXs])|%|[^%\\]/g;
    for (const m of text.matchAll(re)) {
        if (!m[3]) {
            if (m[0] === "%") return false;
            need++;
            continue;
        }
        const a = (rawArgs[arg++] || "").trim(), k = m[3];
        let n;
        if (k === "c") n = 1;
        else if (k === "s") {
            const lits = [...a.matchAll(/"((?:[^"\\]|\\.)*)"/g)];
            if (!lits.length || !/^(?:[^?"]+\?\s*)?"(?:[^"\\]|\\.)*"(?:\s*:\s*"(?:[^"\\]|\\.)*")?$/.test(a)) return false;
            n = Math.max(...lits.map((x) => x[1].length));
        } else {
            const wide = m[2] === "l" || m[2] === "ll" || m[2] === "z";
            const byte = /^\w+$/.test(a) && R("\\b(?:unsigned\\s+char|uint8_t)\\s+" + a + "\\b", "").test(body);
            if (k === "x" || k === "X") n = byte ? 2 : wide ? 16 : 8;
            else n = byte ? 3 : wide ? 20 : 11;
        }
        need += Math.max(n, +m[1] || 0);
    }
    return need <= room;
}
stage("D05", "guarded-accumulator", accGuarded);
stage("D05", "bounded-format", formatBounded);

check("D05-snprintf-accum", "warn", "x += snprintf(...): accumulates the UNclamped would-write count (audit: mathx/schema/url)", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(/\b\w+\s*\+=\s*(?:\(\s*\w+\s*\)\s*)?v?snprintf\s*\(|\b(\w+)\s*=\s*\1\s*\+\s*(?:\(\s*\w+\s*\)\s*)?v?snprintf\s*\(/g)) {
            const open = m.index + m[0].length, close = closeParen(body, open) - 1;
            const rawArgs = [], args = [];
            for (let i = open, d = 0, from = open; i <= close; i++) {
                const ch = i < close ? body[i] : ",";
                if (ch === "(" || ch === "[" || ch === "{") d++;
                else if (ch === ")" || ch === "]" || ch === "}") d--;
                else if (ch === "," && !d) {
                    rawArgs.push(raw.slice(off + from, off + i).trim());
                    args.push(body.slice(from, i).trim());
                    from = i + 1;
                }
            }
            const lhs = /(?:\*\s*)?(?:\b\w+(?:\s*(?:->|\.)\s*)?)*$/.exec(body.slice(Math.max(0, m.index - 40), m.index))[0];
            const acc = squeeze(m[1] || lhs + /^\w+/.exec(m[0])[0]);
            emit(out, new Defect("D05", "warn", path, lineOf(blank, off + m.index),
                bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 70)),
                "snprintf returns needed-length, not written-length; a truncating call poisons the accumulator"),
                { body, acc, size: (args[1] || "").trim(), rawArgs, at: m.index });
        }
    }
});

check("D06-assign-in-cond", "warn", "assignment inside if(...)", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(/\b(if|while)\s*\(/g)) {
            const mEnd = m.index + m[0].length;
            const j = closeParen(body, mEnd);
            const cond = body.slice(mEnd, j - 1);
            for (const a of cond.matchAll(/(?<![=!<>+\-*/%&|^])=(?!=)/g)) {
                const ctx = cond.slice(Math.max(0, a.index - 30), a.index + 30);
                if (/\b(for|sizeof)\b/.test(ctx)) continue;
                const pre = cond.slice(0, a.index);
                if (/\(\s*[\w.\->\[\]]+\s*$/.test(pre)) continue;
                if (m[1] === "while" && pre.split("(").length !== pre.split(")").length) continue;
                out.push(new Defect("D06", "warn", path, lineOf(blank, off + m.index),
                    "if (...) " + pyStrip(ctx), "single = inside a condition (== typo class)"));
            }
        }
    }
});

const FLOAT_NUM = "(?:0[xX][\\da-fA-F]*\\.?[\\da-fA-F]*[pP][-+]?\\d+|(?:\\d+\\.\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?|\\d+[eE][-+]?\\d+)[fFlL]?";
const FLOAT_CONST = "(?:NAN|INFINITY|HUGE_VALF?L?|M_[A-Z0-9_]+|(?:DBL|FLT|LDBL)_(?:MAX|MIN|EPSILON|TRUE_MIN)|__builtin_(?:nan|inf|huge_val)[fl]?(?:\\s*\\([^()]*\\))?)";
const FLOAT_LITERAL = new RegExp("^[-+]?(?:" + FLOAT_NUM + "|" + FLOAT_CONST + ")$");
const FLOAT_CAST = /^\(\s*(?:const\s+)?(?:long\s+)?(?:double|float)\s*\)/;
const INTEGRAL_OF = /^(?:\(\s*(?:const\s+)?(?:long\s+)?(?:double|float)\s*\)\s*\(\s*(?:u?int(?:8|16|32|64)_t|int|long(?:\s+long)?|unsigned(?:\s+(?:int|long))?|size_t)\s*\)|(?:floor|ceil|trunc|round|rint|nearbyint)[fl]?\s*\()/;

function cmpOperand(text, at, dir) {
    let d = 0, i = at;
    for (;;) {
        const c = dir < 0 ? text[i - 1] : text[i];
        if (c === undefined) break;
        if (c === (dir < 0 ? ")" : "(") || c === (dir < 0 ? "]" : "[")) d++;
        else if (c === (dir < 0 ? "(" : ")") || c === (dir < 0 ? "[" : "]")) { if (!d) break; d--; }
        else if (!d) {
            if (";{},?#".includes(c)) break;
            if (c === ":" && text[i + (dir < 0 ? -2 : 1)] !== ":") break;
            const two = dir < 0 ? text.slice(i - 2, i) : text.slice(i, i + 2);
            if (two === "&&" || two === "||" || two === "==" || two === "!=") break;
            if (c === "=" || (dir < 0 && /[\w]/.test(c) && /^return\b/.test(text.slice(i - 6, i)) && !/\w/.test(text[i - 7] || ""))) break;
        }
        i += dir;
    }
    let t = (dir < 0 ? text.slice(i, at) : text.slice(at, i)).trim();
    t = t.replace(/^(?:return|case)\b\s*/, "");
    return t;
}

const NOT_A_TYPE = /^(?:return|else|goto|case|do|if|while|for|switch|sizeof|break|continue|default)$/;
export function declaredNames(text) {
    const names = new Map();
    for (const m of text.matchAll(/(?<![^\s;{}(,])((?:(?:const|static|volatile|register|struct|enum|union|unsigned|signed|__maybe_unused|_Atomic)\s+)*[A-Za-z_]\w*)(?=\s*\*+\s*[A-Za-z_]|\s+[A-Za-z_*])/g)) {
        const words = m[1].split(/\s+/);
        const pre = text.slice(Math.max(0, m.index - 40), m.index).replace(/\s+$/, "");
        if (NOT_A_TYPE.test(words[words.length - 1]) || (pre && !/[;{}(,:)]$|\b(?:else|do)$/.test(pre) && !/\n\s*#[^\n]*$/.test(pre))) continue;
        const isStatic = words.includes("static");
        let d = 0, i = m.index + m[0].length, from = i;
        const take = (end) => {
            const x = /^[\s*]*(?:(?:const|volatile|restrict)\b[\s*]*)*([A-Za-z_]\w*)\s*(?=[=\[;,)]|$)/.exec(text.slice(from, end + 1));
            if (x && !names.has(x[1])) names.set(x[1], isStatic);
        };
        for (; i < text.length; i++) {
            const c = text[i];
            if (c === "(" || c === "[" || c === "{") d++;
            else if (c === ")" || c === "]" || c === "}") { if (!d) break; d--; }
            else if (!d && c === ",") { take(i); from = i + 1; }
            else if (!d && c === ";") break;
        }
        take(i);
    }
    return names;
}

function floatNames(text) {
    const names = new Map();
    for (const m of text.matchAll(/\b(?:long\s+)?(?:double|float)\b(?=[\s*])/g)) {
        let d = 0, i = m.index + m[0].length, from = i;
        const take = (end) => {
            const piece = text.slice(from, end).split("=")[0];
            const x = /^(\s*(?:const\s+|volatile\s+|restrict\s+)*[*\s]*)([A-Za-z_]\w*)\s*(\[|$)/.exec(piece);
            if (x) names.set(x[2], x[1].includes("*") || x[3] === "[");
        };
        for (; i < text.length; i++) {
            const c = text[i];
            if (c === "(" || c === "[" || c === "{") d++;
            else if (c === ")" || c === "]" || c === "}") { if (!d) break; d--; }
            else if (!d && c === ",") {
                take(i);
                from = i + 1;
                if (/^\s*(?:const\s+|unsigned\s+|signed\s+)?(?:struct\s+\w+|int|char|long|short|void|size_t|u?int\d+_t|[A-Z]\w*)\b[\s*]+\w/.test(text.slice(from, from + 60))) break;
            } else if (!d && c === ";") break;
        }
        take(i);
    }
    return names;
}

function floatKind(op, names) {
    let t = op;
    for (;;) {
        const u = t.replace(/^[-+]\s*/, "").replace(FLOAT_CAST, (x) => (x === t ? x : "")).trim();
        const inner = u.startsWith("(") && closeParen(u, 1) === u.length ? u.slice(1, -1).trim() : u;
        if (inner === t) break;
        t = inner;
    }
    if (FLOAT_LITERAL.test(t)) return "literal";
    if (FLOAT_CAST.test(op) && !INTEGRAL_OF.test(op)) return "typed";
    const x = /^(\*\s*)?([A-Za-z_]\w*)\s*(\[.*\])?$/.exec(t);
    if (x && names.has(x[2]) && !!(x[1] || x[3]) === names.get(x[2])) return "typed";
    return null;
}

check("D07-float-eq", "info", "==/!= with a floating literal, floating constant or floating-typed operand", (path, raw, blank, fns, out) => {
    let names = new Map(), upto = -1;
    const spans = fns.map((f) => [f[7], f[7] + f[6].length, f]);
    for (const m of blank.matchAll(/(?<![=!<>+\-*\/%&|^])(==|!=)(?!=)/g)) {
        const l = cmpOperand(blank, m.index, -1), r = cmpOperand(blank, m.index + 2, 1);
        if (!l || !r) continue;
        const span = spans.find((x) => x[0] <= m.index && m.index < x[1]);
        if ((span ? span[0] : -2) !== upto) {
            upto = span ? span[0] : -2;
            names = span ? floatNames(span[2][1] + " ;" + span[2][6]) : new Map();
        }
        const a = floatKind(l, names), b = floatKind(r, names);
        if (!a && !b) continue;
        if (l.replace(/\s+/g, "") === r.replace(/\s+/g, "")) continue;
        if (a !== "literal" && b !== "literal" && (/^(?:NULL|nullptr)$/.test(l) || /^(?:NULL|nullptr)$/.test(r))) continue;
        if (INTEGRAL_OF.test(l) || INTEGRAL_OF.test(r)) continue;
        out.push(new Defect("D07", "info", path, lineOf(blank, m.index),
            bodyRaw(raw, Math.max(0, m.index - 30), blank.slice(Math.max(0, m.index - 30), m.index + 30)),
            "float equality (tolerance compare unless value is exact by construction)"));
    }
});

const D08_WRITER = "strcat|strncat|strcpy|strncpy|stpcpy|memcpy|memmove|memset|snprintf|sprintf|vsnprintf|fread|fgets|read|recv|strlcpy|strlcat";
function d08Changed(between, v) {
    const base = /[A-Za-z_]\w*/.exec(v)[0];
    const ids = [base, ...(v.match(/\[([A-Za-z_]\w*)\]/g) || []).map((x) => x.slice(1, -1))].join("|");
    return R("(?<![\\w.>])(?:" + ids + ")\\s*(?:=(?!=)|\\+\\+|--|[-+]=)|(?:\\+\\+|--)\\s*(?:" + ids + ")\\b|(?<![\\w.>])" + base + "(?:(?:->|\\.)\\w+)*\\s*\\[[^\\]]*\\]\\s*=(?!=)|(?:[;{}]\\s*)\\*\\s*\\(?\\s*" + base + "\\b[^;=]*=(?!=)|&\\s*" + base + "\\b|\\b(?:" + D08_WRITER + ")\\s*\\(\\s*(?:\\([^()]*\\)\\s*)?" + base + "\\b", "").test(between);
}
function d08Returned(body, a, b) {
    const semi = body.indexOf(";", a);
    return semi >= 0 && semi < b && /(?<![\w.>])return\b[^;{}]*$/.test(body.slice(Math.max(0, a - 300), a));
}
check("D08-strlen-repeat", "warn", "strlen(s) computed 2+ times in one function (repo-fixed pattern)", (path, raw, blank, fns, out) => {
    for (const [name, , , , , , body, off] of fns) {
        const seen = new Map();
        for (const m of body.matchAll(/(?<![\w.>])(?:__builtin_)?strlen\s*\(/g)) {
            const open = m.index + m[0].length;
            const v = unwrap(body.slice(open, closeParen(body, open) - 1)).replace(/\s+/g, "");
            if (!/^\**[A-Za-z_]\w*(?:(?:->|\.)\w+|\[\w*\])*$/.test(v)) continue;
            if (!seen.has(v)) seen.set(v, []);
            seen.get(v).push(m.index);
        }
        for (const [v, poss] of seen) {
            let hits = 0, first = -1;
            for (let i = 1; i < poss.length && first < 0; i++) {
                for (let j = i - 1; j >= 0; j--) {
                    if (otherArm(body, poss[j], poss[i]) || d08Returned(body, poss[j], poss[i]) || d08Changed(body.slice(poss[j], poss[i]), v)) continue;
                    first = poss[j];
                    break;
                }
            }
            if (first >= 0) {
                hits = poss.length;
                out.push(new Defect("D08", "warn", path, lineOf(blank, off + first),
                    "strlen(" + v + ") x" + hits + " in " + name,
                    "hoist the length: every repeat rescans the string"));
            }
        }
    }
});

const D09_SECRET = /crypt|argon|blake|scram|hmac|aead|tls|ssh|wireguard|wg-|jwt|dyn-hash|oauth|otp|dkim|x509|kdf/i;
check("D09-memset-dce", "warn", "memset() on a buffer with no later read (DCE risk; audit S10)", (path, raw, blank, fns, out) => {
    const wrappers = [];
    for (const m of blank.matchAll(/^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)\(\s*(\w+)[^()]*\)[ \t]*(?:__builtin_)?memset\s*\(\s*\(?\s*(\w+)\b/gm)) if (m[2] === m[3]) wrappers.push(m[1]);
    const calls = R("(?<![\\w.>])(?:__builtin_)?(memset|bzero" + wrappers.map((w) => "|" + w).join("") + ")\\s*\\(", "g");
    for (const [, sig, , , , , body, off] of fns) {
        const decls = declsOf(body), params = paramKinds(sig);
        let loops = null;
        for (const m of body.matchAll(R(calls.source, "g"))) {
            const open = m.index + m[0].length, ce = closeParen(body, open);
            const arg = unwrap(splitTopArgs(body.slice(open, ce - 1))[0] || "");
            const x = /^&?\s*([A-Za-z_]\w*)/.exec(arg);
            if (!x) continue;
            const v = x[1], d = decls.get(v);
            if (d && d.static) continue;
            const own = !!d && !arg.includes("->") && (d.dims > 0 && !(d.ptr && /\[/.test(arg)) || !d.ptr && !d.dims);
            let rest = body.slice(ce);
            if (loops === null) loops = [...body.matchAll(/\b(?:for|while|do)\b/g)].map((lp) => {
                const j = lp[0] === "do" ? lp.index + 2 : closeParen(body, body.indexOf("(", lp.index) + 1);
                return [lp.index, j, j + d30Loop(body, j).length + 2];
            });
            for (const [at, j, end] of loops) if (m.index > j && m.index < end) rest = body.slice(at, m.index) + rest;
            const FREES = "(?<![\\w.>])(?:free|js_free|js_free_rt)\\s*\\(\\s*(?:\\w+\\s*,\\s*)?(?:\\([^()]*\\)\\s*)?&?\\s*" + v + "\\s*\\)";
            const freed = R(FREES, "").test(rest);
            const others = rest.replace(R(FREES, "g"), " ");
            if (R("(?<![\\w.>])" + v + "\\b", "").test(others)) continue;
            if (!own && !freed && !(params.has(v) && D09_SECRET.test(relp(path)))) continue;
            if (!d && !params.has(v) && !freed) continue;
            out.push(new Defect("D09", "warn", path, lineOf(blank, off + m.index),
                bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 50)),
                "memset with no later read: the optimizer may delete it (key material must use explicit_bzero/memset_s)"));
        }
    }
});

const D10_SIZED = /(?<![\w.>])(?:__builtin_)?(memcpy|memmove|memset|memcmp|strncpy|strncmp|snprintf|vsnprintf|fgets|fread|fwrite|read|write|recv|send|strlcpy|strlcat|bzero|explicit_bzero)\s*\(/g;
check("D10-sizeof-param", "warn", "sizeof(pointer-parameter) as a size argument", (path, raw, blank, fns, out) => {
    for (const [, sig, , , , , body, off] of fns) {
        const params = fnParams(sig), decls = declsOf(body), kinds = paramKinds(sig);
        const local = (n) => { const d = decls.get(n); return !!d && d.ptr && !d.dims; };
        for (const s of body.matchAll(/\bsizeof\s*(?:\(\s*(\w+)\s*\)|\s+(\w+))\s*\/\s*sizeof\s*(?:\(\s*)?(?:\*\s*(\w+)|(\w+)\s*\[\s*0\s*\])/g)) {
            const n = s[1] || s[2];
            if (n !== (s[3] || s[4]) || !(kinds.get(n) || local(n)) || R("\\b" + n + "\\s*\\[[^\\]]*\\]\\s*(?=[,)])", "").test(sig)) continue;
            out.push(new Defect("D10", "warn", path, lineOf(blank, off + s.index), s[0],
                "sizeof(" + n + ")/sizeof(element) where " + n + " is a pointer: not the element count"));
        }
        if (!params.size && !/\*/.test(body)) continue;
        for (const a of sig.slice(sig.indexOf("(")).matchAll(/\b(\w+)\s*\[[^\]]*\]\s*(?=[,)])/g)) {
            for (const s of body.matchAll(R("\\bsizeof\\s*(?:\\(\\s*" + a[1] + "\\s*\\)|\\s+" + a[1] + "\\b(?!\\s*(?:\\[|\\.|->)))", "g"))) {
                if (/\b(?:memcpy|memmove|memset|strncpy|snprintf)\s*\([^;]*$/.test(body.slice(Math.max(0, s.index - 120), s.index))) continue;
                out.push(new Defect("D10", "warn", path, lineOf(blank, off + s.index), s[0],
                    "sizeof(" + a[1] + ") where " + a[1] + " is an array parameter: it is a pointer, not the array size"));
            }
        }
        for (const m of body.matchAll(D10_SIZED)) {
            const j = closeParen(body, m.index + m[0].length);
            const call = body.slice(m.index, j);
            const args = splitTopArgs(body.slice(m.index + m[0].length, j - 1));
            for (const s of call.matchAll(/\bsizeof\s*(?:\(\s*(\w+)\s*\)|\s+(\w+)\b(?!\s*(?:\[|\.|->|\()))/g)) {
                const n = s[1] || s[2];
                if (!params.has(n) && !local(n)) continue;
                if (args.some((a) => R("^(?:\\([^()]*\\)\\s*)?&\\s*" + n + "$", "").test(a))) continue;
                if (R("\\*\\s*\\*\\s*" + n + "\\b", "").test(sig + " " + body.slice(0, m.index)) && args.some((a) => /[\w)\]]\s*\*\s*sizeof|sizeof\s*(?:\([^()]*\)|\w+)\s*\*/.test(a))) continue;
                if (/\/\s*sizeof/.test(call.slice(s.index + s[0].length, s.index + s[0].length + 10))) continue;
                emit(out, new Defect("D10", "warn", path, lineOf(blank, off + m.index), call.slice(0, 90),
                    "sizeof(" + n + ") where " + n + " is a pointer: sizeof(ptr)==8, not the buffer size"), { sig, name: n });
            }
        }
    }
});

const D10_SCALAR = "(?:double|float|char|short|int|long|unsigned|signed|bool|_Bool|size_t|ssize_t|u?int(?:8|16|32|64)_t)";
stage("D10", "scalar-by-value", (c) => R("[(,]\\s*(?:const\\s+)?(?:" + D10_SCALAR + "\\s+)+" + c.name + "\\s*[,)]", "").test(c.sig.slice(c.sig.indexOf("("))));

const LOCK_PAIRS = [["pthread_mutex_(?:try)?lock", "pthread_mutex_unlock"],
    ["pthread_rwlock_rdlock", "pthread_rwlock_unlock"],
    ["pthread_rwlock_wrlock", "pthread_rwlock_unlock"]];
const STMT_CACHE = new Map();
export function parseStmts(body) {
    const hit = STMT_CACHE.get(body);
    if (hit) return hit;
    const n = body.length;
    let i = 0;
    const ws = () => {
        for (;;) {
            while (i < n && " \t\r\n".includes(body[i])) i++;
            if (body[i] !== "#") return;
            while (i < n && !(body[i] === "\n" && body[i - 1] !== "\\")) i++;
        }
    };
    const paren = () => {
        ws();
        if (body[i] !== "(") return ["", i];
        const from = i;
        i = closeParen(body, i + 1);
        return [body.slice(from + 1, i - 1), from + 1];
    };
    const WORD = /[A-Za-z_]\w*/y;
    function stmt(depth) {
        ws();
        if (i >= n || depth > 200) { i = n; return { k: "", text: "", at: n }; }
        const start = i;
        if (body[i] === "{") {
            i++;
            const list = [];
            for (;;) {
                ws();
                if (i >= n || body[i] === "}") break;
                const before = i;
                list.push(stmt(depth + 1));
                if (i === before) i++;
            }
            i++;
            return { k: "{", list, at: start, end: i };
        }
        WORD.lastIndex = i;
        const w = WORD.exec(body);
        const k = w ? w[0] : "";
        const lab = w && /^\s*:(?!:)/.exec(body.slice(i + k.length, i + k.length + 40));
        if (k === "case" || (k === "default" && lab)) {
            while (i < n && !(body[i] === ":" && body[i + 1] !== ":" && body[i - 1] !== ":")) i++;
            i++;
            return { k: "case", body: stmt(depth + 1), at: start, end: i };
        }
        if (lab) {
            i += k.length + lab[0].length;
            return { k: "label", name: k, body: stmt(depth + 1), at: start, end: i };
        }
        if (k === "if") {
            i += 2;
            const [c, at] = paren();
            const a = stmt(depth + 1);
            const save = i;
            ws();
            let b = null;
            if (/^else\b/.test(body.slice(i, i + 5))) { i += 4; b = stmt(depth + 1); } else i = save;
            return { k: "if", c, cat: at, a, b, at: start, end: i };
        }
        if (k === "for" || k === "while" || k === "switch") {
            i += k.length;
            const [c, at] = paren();
            const inner = stmt(depth + 1);
            return { k, c, cat: at, body: inner, at: start, end: i };
        }
        if (k === "do") {
            i += 2;
            const inner = stmt(depth + 1);
            ws();
            let c = "", at = i;
            if (/^while\b/.test(body.slice(i, i + 6))) {
                i += 5;
                [c, at] = paren();
                ws();
                if (body[i] === ";") i++;
            }
            return { k: "do", c, cat: at, body: inner, at: start, end: i };
        }
        const mac = /^[A-Z_][A-Z0-9_]+\s*\(/.exec(body.slice(i, i + 80));
        if (mac) {
            const j = closeParen(body, i + mac[0].length);
            if (/^[ \t\r]*\n\s*[#A-Za-z_}]/.test(body.slice(j, j + 200))) {
                i = j;
                return { k: "", text: body.slice(start, i), at: start, end: i };
            }
        }
        let d = 0;
        while (i < n) {
            const c = body[i];
            if (c === "(" || c === "{" || c === "[") d++;
            else if (c === ")" || c === "]") d--;
            else if (c === "}") { if (!d) break; d--; }
            else if (c === ";" && !d) { i++; break; }
            i++;
        }
        return { k: k === "return" || k === "goto" || k === "break" || k === "continue" ? k : "", text: body.slice(start, i), at: start, end: i };
    }
    const list = [];
    ws();
    while (i < n) {
        const before = i;
        list.push(stmt(0));
        ws();
        if (i === before) i++;
    }
    const root = { k: "top", list, at: 0 };
    if (STMT_CACHE.size >= 512) STMT_CACHE.clear();
    STMT_CACHE.set(body, root);
    return root;
}

export function pathWalk(body, h) {
    let budget = 4000 + (body.length >> 1), overflow = false;
    const labels = new Map(), brk = [], none = new Set();
    const union = (a, b) => {
        if (!b.size) return a;
        if (!a.size) return b;
        for (const x of b) if (!a.has(x)) return new Set([...a, ...b]);
        return a;
    };
    const apply = (st, text, at) => (st.size ? h.stmt(text, st, at) : st);
    const passed = new Set();
    let back = false;
    const jumpTo = (name, st) => {
        const old = labels.get(name) || none;
        if (passed.has(name) && [...st].some((x) => !old.has(x))) back = true;
        labels.set(name, union(old, st));
    };
    const cond = (st, text, at) => {
        const s2 = apply(st, text, at);
        return h.cond && s2.size ? h.cond(text, s2, at) : [s2, s2];
    };
    function run(node, st) {
        if (--budget < 0) { overflow = true; return st; }
        const k = node.k;
        if (k === "{" || k === "top") {
            for (const x of node.list) st = run(x, st);
            return st;
        }
        if (k === "case") {
            const sw = brk.length ? brk[brk.length - 1].entry : none;
            return run(node.body, union(st, sw));
        }
        if (k === "label") {
            passed.add(node.name);
            return run(node.body, union(st, labels.get(node.name) || none));
        }
        if (k === "if") {
            const [t, f] = cond(st, node.c, node.cat);
            const a = run(node.a, t);
            return union(a, node.b ? run(node.b, f) : f);
        }
        if (k === "for" || k === "while") {
            let init = st, test = node.c, testAt = node.cat;
            const parts = k === "for" ? node.c.split(";") : null;
            const three = !!parts && parts.length === 3;
            if (three) {
                init = apply(st, parts[0], node.cat);
                test = parts[1];
                testAt = node.cat + parts[0].length + 1;
            }
            const [t, f] = cond(init, test, testAt);
            const fr = { entry: none, out: none, cont: none };
            brk.push(fr);
            const a = run(node.body, t);
            let step = union(a, fr.cont);
            if (three) step = apply(step, parts[2], node.cat);
            if (h.loops && step.size) {
                const [t2] = cond(step, test, testAt);
                if ([...t2].some((x) => !t.has(x))) step = union(step, union(run(node.body, t2), fr.cont));
            }
            brk.pop();
            const always = three ? /^\s*$/.test(test) : /^\s*(?:1|true|TRUE)\s*$/.test(test);
            if (always) return fr.out;
            return union(union(step.size ? cond(step, test, testAt)[1] : none, f), fr.out);
        }
        if (k === "switch") {
            const t = apply(st, node.c, node.cat);
            const fr = { entry: t, out: none, cont: none };
            brk.push(fr);
            const a = run(node.body, none);
            brk.pop();
            const has = (x) => x.k === "case" && /^default\b/.test(body.slice(x.at, x.at + 8)) || (x.k === "case" && has(x.body)) || (x.list || []).some(has);
            return union(union(a, fr.out), has(node.body) ? none : t);
        }
        if (k === "do") {
            const fr = { entry: none, out: none, cont: none };
            brk.push(fr);
            let end = union(run(node.body, st), fr.cont);
            brk.pop();
            if (node.c) {
                const [, f] = cond(end, node.c, node.cat);
                if (!/^\s*0\s*$/.test(node.c)) end = f;
            }
            return union(end, fr.out);
        }
        const text = node.text;
        if (h.jumps && st.size) for (const l of h.jumps(text)) jumpTo(l, st);
        const next = apply(st, text, node.at);
        if (k === "return") {
            if (next.size) h.exit(text, next, node.at);
            return none;
        }
        if (k === "goto") {
            const g = /goto\s+(\w+)/.exec(text);
            if (g) jumpTo(g[1], next);
            return none;
        }
        if (k === "break" || k === "continue") {
            for (let b = brk.length - 1; b >= 0; b--) {
                if (k === "continue" && brk[b].entry.size) continue;
                if (k === "break") brk[b].out = union(brk[b].out, next);
                else brk[b].cont = union(brk[b].cont, next);
                break;
            }
            return none;
        }
        if (/^\s*(?:abort|exit|_exit|__builtin_trap|__builtin_unreachable)\s*\(/.test(text)) return none;
        return next;
    }
    const tree = parseStmts(body);
    let st = run(tree, new Set(h.start));
    if (h.jumps && back) st = run(tree, new Set(h.start));
    if (st.size) h.exit("", st, body.length - 1);
    return overflow;
}

function lockPaths(body, lk, ul) {
    const isLk = new RegExp("\\b" + lk + "\\s*\\(", "g"), isUl = new RegExp("\\b" + ul + "\\s*\\(", "g");
    let leak = false;
    const overflow = pathWalk(body, {
        start: [0],
        stmt: (text, st) => {
            if (!text.includes("lock")) return st;
            const d = (text.match(isLk) || []).length - (text.match(isUl) || []).length;
            return d ? new Set([...st].map((x) => Math.max(-3, Math.min(3, x + d)))) : st;
        },
        exit: (text, st) => { if ([...st].some((x) => x !== 0)) leak = true; },
    });
    return leak || overflow;
}
check("D11-lock-balance", "warn", "pthread lock/unlock counts differ in one function", (path, raw, blank, fns, out) => {
    for (const [name, , l0, , , , body] of fns) {
        for (const [lk, ul] of LOCK_PAIRS) {
            const nl = count("\\b" + lk + "\\s*\\(", body);
            const nu = count("\\b" + ul + "\\s*\\(", body);
            if (!nl && !nu) continue;
            if (/lock|acquire|release|enter|leave/i.test(name) && /^\{\s*[\w.>-]+\s*\([^;{}]*\)\s*;\s*\}$/.test(body)) continue;
            if (/trylock/.test(body) ? nl !== nu : lockPaths(body, lk, ul)) {
                out.push(new Defect("D11", "warn", path, l0, name + ": " + nl + " " + lk.replace("(?:try)?", "") + " vs " + nu + " " + ul,
                    "lock/unlock imbalance in one function (early returns need cleanup labels)"));
            }
        }
    }
});

check("D12-js-reentry", "warn", "dyn_res_get/dyn_plain_get BEFORE a JS-invoking call (violates the coerce-then-resolve doctrine)", (path, raw, blank, fns, out) => {
    const jsrun = /\b(JS_GetProperty\w*|JS_ToCString\w*|dyn_nat_cstring_nonul\w*|JS_To(?!Bool)[A-Z]\w*|JS_Call\w*|JS_Invoke\w*|JS_ValueToAtom|JS_Eval\w*|JS_HasProperty|JS_GetOwnPropertyNames|JS_SetProperty\w*|JS_DefineProperty\w*)\s*\(/g;
    const get = /\b(dyn_res_get|dyn_plain_get|dyn_res_native)\s*\(/g;
    for (const [name, , , , , , body, off] of fns) {
        const g = [...body.matchAll(get)].find((x) => /(?<![=!<>])=\s*(?:\([^()]*\)\s*)?$/.test(body.slice(Math.max(0, x.index - 80), x.index)));
        if (!g) continue;
        jsrun.lastIndex = g.index + g[0].length;
        let j = jsrun.exec(body);
        while (j && /^JS_(?:Set|Define)Property/.test(j[1])) {
            const t = (splitTopArgs(body.slice(j.index + j[0].length, closeParen(body, j.index + j[0].length) - 1))[1] || "").trim();
            if (!/^\w+$/.test(t) || !R("\\b" + t + "\\s*=\\s*JS_New\\w*\\s*\\(", "").test(body)) break;
            j = jsrun.exec(body);
        }
        while (j && /^JS_To(?:CString\w*|Float64|Int32|Uint32|Int64|Index)$/.test(j[1])) {
            const args = body.slice(j.index + j[0].length, closeParen(body, j.index + j[0].length) - 1);
            const av = /\bargv\s*\[\s*(\d+)\s*\]/.exec(args);
            const kind = /ToCString|cstring_nonul/.test(j[1]) ? "String" : "Number";
            if (!av || !R("!\\s*JS_Is" + kind + "\\s*\\(\\s*argv\\s*\\[\\s*" + av[1] + "\\s*\\]\\s*\\)", "").test(body.slice(0, j.index))) break;
            j = jsrun.exec(body);
        }
        if (j) {
            const res = /(\w+)\s*=\s*(?:\([^()]*\)\s*)?$/.exec(body.slice(Math.max(0, g.index - 80), g.index));
            emit(out, new Defect("D12", "warn", path, lineOf(blank, off + j.index),
                bodyRaw(raw, off + j.index, body.slice(j.index, j.index + 60)),
                name + " resolves the native handle then runs user JS; user JS can close()/dispose the resource mid-call -- coerce args FIRST (dyna-nat.h contract)"),
                { res: g[1] === "dyn_res_get" && res ? res[1] : null, between: body.slice(g.index, j.index), body, gat: g.index, jat: j.index });
        }
    }
});

stage("D12", "held-resource", (c) => {
    if (!c.res) return false;
    const m = R("[;{}]\\s*dyn_res_hold\\s*\\(\\s*ctx\\s*,\\s*" + c.res + "\\s*\\)\\s*;", "").exec(c.between);
    if (!m) return false;
    const p = c.gat + m.index + m[0].indexOf("dyn_res_hold");
    const spans = (x) => !!x && x.at <= c.jat && c.jat < x.end;
    const holds = (x) => !!x && x.at <= p && p < x.end;
    return stmtPath(c.body, p).every(({ node }) => {
        if (node.k === "if") return spans(holds(node.a) ? node.a : node.b);
        if (node.k === "for" || node.k === "while" || node.k === "do") return spans(node);
        return node.k !== "switch";
    });
});

check("D13-blocking-io", "warn", "blocking filesystem call inside the reactor core (aio/evloop)", (path, raw, blank, fns, out) => {
    if (!/dyna?-(?:aio|evloop|reactor)|event-loop/.test(path)) return;
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(/(?<![\w.]|->)(fopen|open|fsync|fdatasync|opendir|readdir|readlink|realpath|stat|lstat|access|ftruncate|unlink|rename|mkdir|rmdir|remove|getaddrinfo|getnameinfo|sleep|usleep|nanosleep|system|popen)\s*\(/g)) {
            if (m[1] === "getaddrinfo" && /\bAI_NUMERICHOST\b/.test(body.slice(Math.max(0, m.index - 400), m.index))) continue;
            out.push(new Defect("D13", "warn", path, lineOf(blank, off + m.index),
                bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 50)),
                m[1] + ": blocking fs call in the reactor core stalls every connection -- offload to the disk pool"));
        }
    }
});

check("D14-loop-counter-write", "info", "for-loop counter assigned inside the body", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(/\bfor\s*\(\s*(?:\w+\s+)*(\w+)\s*=/g)) {
            const v = m[1];
            let j = closeParen(body, m.index + m[0].length);
            while (j < body.length && " \t\r\n".includes(body[j])) j++;
            if (j >= body.length) continue;
            let e = j, bd = 0;
            if (body[j] !== "{") { e = body.indexOf(";", j); if (e < 0) continue; e++; }
            else while (e < body.length) {
                const c = body[e];
                if (c === "{") bd++;
                else if (c === "}") {
                    bd--;
                    if (bd === 0) break;
                }
                e++;
            }
            const inner = body.slice(j, e);
            const w = R("(?:\\+\\+|--)\\s*" + v + "\\b(?!\\s*(?:->|\\.|\\[))|(?<![\\w.]|->)" + v + "\\s*(?:\\+\\+|--|(?:[-+*/%&|^]|<<|>>)?=(?!=))").exec(inner);
            if (w) {
                out.push(new Defect("D14", "info", path, lineOf(blank, off + j + w.index),
                    bodyRaw(raw, off + j + w.index, inner.slice(w.index, w.index + 40)),
                    "loop counter '" + v + "' modified in body"));
            }
        }
    }
});

const JS_OWNED = /(?<![\w>.\]])([A-Za-z_]\w*)\s*=(?!=)\s*(?:\([^()]*\)\s*)?(JS_GetProperty(?:Str|Uint32|Int64|Value|Internal|Internal2)?|JS_GetPrototype|JS_ToString|JS_ToStringInternal|JS_ToPropertyKey|JS_ToNumeric|JS_ToObject|JS_NewObject\w*|JS_NewArray|JS_NewArrayBuffer\w*|JS_NewUint8Array\w*|JS_NewTypedArray\w*|JS_NewString\w*|JS_NewAtomString|JS_NewError|JS_NewCFunction\w*|JS_Call|JS_CallConstructor\w*|JS_Invoke|JS_DupValue(?:RT)?|JS_GetGlobalObject|JS_GetException|JS_AtomToString|JS_AtomToValue|JS_ParseJSON\w*|JS_JSONStringify|JS_Eval\w*|JS_ToCString(?:Len2?)?|JS_AtomToCString|JS_ValueToAtom|JS_NewAtom(?:Len|UInt32)?|JS_DupAtom(?:RT)?)\s*\(/g;
const JS_CONSUMES = new Map([["JS_FreeValue", [1]], ["JS_FreeValueRT", [1]], ["JS_FreeCString", [1]], ["JS_FreeAtom", [1]], ["JS_FreeAtomRT", [1]],
    ["JS_Throw", [1]], ["JS_SetOpaque", [1]], ["set_value", [2]], ["JS_SetModuleExport", [3]], ["JS_SetModulePrivateValue", [2]],
    ["JS_SetClassProto", [2]], ["JS_SetObjectData", [2]], ["JS_CallFree", [1]], ["JS_InvokeFree", [1]], ["JS_EvalFunction", [1]], ["JS_NewIterResult", [1]],
    ["JS_NewRegexp", [1, 2]], ["JS_GetPrototypeFree", [1]], ["JS_GetPropertyValue", [2]], ["JS_DefinePropertyValueValue", [2, 3]], ["JS_DefinePropertyValueStr", [3]], ["JS_NewAtomStr", [1]], ["JS_NewSymbol", [1]], ["JS_SetTemplateCell", [3]]]);
const JS_CONSUMES_FAMILY = [[/^(?:JS_\w*Free|JS_ConcatString\d?|JS_CompactBigInt)$/, [0, 1, 2, 3, 4]], [/^JS_SetPropertyValue$/, [2, 3]], [/^JS_(?:SetProperty\w*|DefinePropertyValue\w*|CreateDataProperty\w*)$/, [3]], ];
const JS_BORROWS = /^(?:JS_\w+|if|while|switch|sizeof)$/;
const SIGS = new Map();
let SIG_SCOPE = null;

function sigsOf(path, text) {
    const hit = SIGS.get(path);
    if (hit) return hit;
    const out = new Map();
    for (const m of blankC(text).matchAll(/\b([A-Za-z_]\w*)\s*\(([^(){};]*)\)\s*(?:[A-Z_][A-Z0-9_]*\s*)?[;{]/g)) {
        if (!/\bJSValue(?:Const)?\b/.test(m[2])) continue;
        const owned = [];
        splitTopArgs(m[2]).forEach((p, i) => { if (/^(?:const\s+)?JSValue\s+\w*$/.test(p)) owned.push(i); });
        out.set(m[1], owned);
    }
    SIGS.set(path, out);
    return out;
}

function scopeSigs(path, raw) {
    const all = new Map(sigsOf(path, raw));
    const seen = d22Headers(path, raw, 0, new Set());
    if (/\.inc\.c$/.test(path)) for (const h of ["engine-internal.h", "engine-shared.h", "dynajs.h"]) d22Headers("src/x.c", "#include \"" + h + "\"", 0, seen);
    for (const h of seen) {
        for (const [k, v] of sigsOf(h, D22_HDR.get(h))) if (!all.has(k)) all.set(k, v);
    }
    return all;
}
const JS_TAKES = /free|consume|take|steal|adopt|own|push|add|set|put|store|define|append|insert|release|drop|resolve|reject|settle|enqueue|move|init|new|create|wrap|attach|register|reg_|give|ret|done|fail|finish/i;

function jsTakes(callee, argAt, valueRef) {
    let at = JS_CONSUMES.get(callee);
    if (!at) {
        const fam = JS_CONSUMES_FAMILY.find((x) => x[0].test(callee));
        if (fam) at = fam[1];
    }
    if (at) return at.includes(argAt);
    if (JS_BORROWS.test(callee)) return false;
    const sig = valueRef === "v" && SIG_SCOPE ? SIG_SCOPE.get(callee) : undefined;
    if (sig) return sig.includes(argAt);
    return valueRef === "v" ? JS_TAKES.test(callee) : valueRef === "a" ? /free|take|steal|adopt|own|add|push|insert|store|define|new/i.test(callee) : /free|take|steal|adopt|own/i.test(callee);
}

function jsFates(v, text, kind) {
    if (R("(?:->|\\.|\\])\\s*\\w*\\s*=\\s*JS_VALUE_GET_(?:PTR|STRING|OBJ|STRING_ROPE)\\s*\\(\\s*" + v + "\\s*\\)", "").test(text)) return true;
    for (const m of text.matchAll(R("(?<![\\w>.])" + v + "\\b(?!\\s*(?:->|\\.|\\[))", "g"))) {
        let d = 0, comma = 0, calls = 0, k = m.index - 1;
        for (; k >= 0; k--) {
            const c = text[k];
            if (c === ")" || c === "]") d++;
            else if (c === "[") d--;
            else if (c === "," && !d) comma++;
            else if (c === "(") {
                if (d) { d--; continue; }
                const x = /([A-Za-z_]\w*)\s*$/.exec(text.slice(Math.max(0, k - 80), k));
                if (!x) continue;
                if (!/^(?:if|while|for|switch|return|sizeof)$/.test(x[1])) {
                    calls++;
                    if (jsTakes(x[1], comma, kind)) return true;
                }
                comma = 0;
            }
        }
        const before = text.slice(0, m.index), after = text.slice(m.index + m[0].length);
        if (!calls && /(?<![=!<>])=\s*(?:\([^()]*\)\s*)?$|[{,]\s*$|[^&|]\?\s*$|[^:]:\s*$|\breturn\b[\s(]*$/.test(before) && !/^\s*(?:[=!<>]=|[<>?&|])/.test(after)) return true;
        if (/(?:^|[^&])&\s*$/.test(before)) return true;
    }
    return false;
}

function jsCond(v, text, st) {
    if (R("^\\s*(?:unlikely\\s*\\(\\s*)?(?:!\\s*\\(\\s*" + v + "\\s*=(?!=)|!\\s*\\(?\\s*\\(\\s*" + v + "\\s*=(?!=)|JS_IsException\\s*\\(\\s*" + v + "\\s*=(?!=))|\\(\\s*" + v + "\\s*=(?!=)[\\s\\S]*\\)\\s*==\\s*(?:NULL|0|JS_ATOM_NULL)\\s*\\)", "").test(text) && !text.includes("&&"))
        return [new Set([0]), st];
    const t = text.trim().replace(/^(?:likely|unlikely)\s*\(([\s\S]*)\)$/, "$1").trim();
    const or = t.includes("||"), and = t.includes("&&");
    if (or && and) return [st, st];
    const isT = R("^(?:unlikely\\s*\\(\\s*)?(?:JS_Is(?:Exception|Undefined|Null|Number|Bool|Uninitialized)\\s*\\(\\s*" + v + "\\s*\\)|JS_VALUE_GET_(?:NORM_)?TAG\\s*\\(\\s*" + v + "\\s*\\)\\s*==\\s*JS_TAG_(?:INT|BOOL|FLOAT64|NULL|UNDEFINED|EXCEPTION)|" + v + "\\s*==\\s*(?:NULL|JS_ATOM_NULL|0))\\)?$", "");
    const isHeld = R("^(?:" + v + "|" + v + "\\s*!=\\s*(?:NULL|JS_ATOM_NULL|0)|JS_VALUE_GET_(?:NORM_)?TAG\\s*\\(\\s*" + v + "\\s*\\)\\s*!=\\s*JS_TAG_(?:INT|BOOL|FLOAT64|NULL|UNDEFINED|EXCEPTION|UNINITIALIZED))$", "");
    const truths = t.split(/\|\||&&/).map((raw) => {
        let atom = raw.trim(), neg = false;
        while (/^!(?!=)/.test(atom)) { neg = !neg; atom = atom.slice(1).trim(); }
        while (atom.startsWith("(") && closeParen(atom, 1) === atom.length) atom = atom.slice(1, -1).trim();
        if (isT.test(atom)) return !neg;
        if (isHeld.test(atom)) return neg;
        return null;
    });
    const zero = new Set([0]);
    const yes = or ? truths.every((x) => x === true) : truths.some((x) => x === true);
    const no = and ? truths.every((x) => x === false) : truths.some((x) => x === false);
    return [yes ? zero : st, no ? zero : st];
}

check("D15-js-value-balance", "info", "owned JSValue/JSAtom/C string: a path leaves the function without releasing it, or the gets exceed the frees by 4+", (path, raw, blank, fns, out) => {
    SIG_SCOPE = null;
    for (const [name, sig, l0, , , , body, off] of fns) {
        const g = count("\\bJS_GetProperty(?:Str|Uint32|Int64|Value|Internal|Internal2)?\\s*\\(", body) + count("\\bJS_ToCString(?:Len2?)?\\s*\\(", body);
        const f = count("\\bJS_FreeValue(?:RT)?\\s*\\(", body) + count("\\bJS_FreeCString\\s*\\(", body);
        if (g - f >= 4) {
            out.push(new Defect("D15", "info", path, l0, name + ": " + g + " gets vs " + f + " frees",
                "owned-JSValue surplus in one function -- early-return paths are the usual leak; verify each goto/err label frees"));
        }
        const owned = new Map();
        let decls = null;
        for (const m of body.matchAll(JS_OWNED)) {
            const pre = body.slice(Math.max(0, m.index - 60), m.index);
            const star = /\*\s*$/.exec(pre);
            if (star && !/[A-Za-z_]\w*[\s*]*\*\s*$/.test(pre.replace(/\b(?:else|do|return)\b/g, ";"))) continue;
            if (!decls) decls = declaredNames(body);
            if (decls.get(m[1]) !== false && !fnParams(sig).has(m[1])) continue;
            owned.set(m[1], /CString/.test(m[2]) ? "s" : /Atom(?!ToString|ToValue|String)/.test(m[2]) ? "a" : "v");
        }
        if (owned.size && !SIG_SCOPE) SIG_SCOPE = scopeSigs(path, raw);
        for (const [v, kind] of owned) {
            const flags = new Set();
            const alias = new Set([v]);
            for (const m of body.matchAll(R("(?<![\\w>.])([A-Za-z_]\\w*)\\s*=\\s*" + v + "\\s*=\\s*JS_", "g"))) alias.add(m[1]);
            for (const m of body.matchAll(R("(?<![\\w>.])" + v + "\\s*=\\s*([A-Za-z_]\\w*)\\s*=\\s*JS_", "g"))) alias.add(m[1]);
            for (const m of body.matchAll(R("\\bif\\s*\\(\\s*([A-Za-z_]\\w*)\\s*\\)\\s*\\{?\\s*JS_(?:Free\\w*|Throw)\\s*\\(\\s*\\w+\\s*,\\s*(?:\\([^()]*\\)\\s*)?" + v + "\\s*\\)", "g")))
                if (m[1] !== v && (R("\\b" + m[1] + "\\s*=\\s*(?:1|true|TRUE)\\b", "").test(body) || R("\\bif\\s*\\(\\s*" + m[1] + "\\s*\\)\\s*\\{?[^{}]*(?<![\\w>.])" + v + "\\s*=\\s*JS_", "").test(body))) flags.add(m[1]);
            const immediate = R("(?<![\\w>.*\\]])" + v + "\\s*=(?!=)\\s*(?:JS_UNDEFINED|JS_NULL|JS_UNINITIALIZED|JS_FALSE|JS_TRUE|JS_EXCEPTION|NULL|JS_ATOM_NULL)\\s*[;,]", "");
            const get = R(JS_OWNED.source.replace("([A-Za-z_]\\w*)", "(" + v + ")(?![\\w])"), "g");
            const has = R("\\b" + v + "\\b", "");
            let leak = -1;
            const hit = (at) => { if (leak < 0) leak = at; };
            pathWalk(body, {
                start: [0],
                loops: true,
                stmt: (text, st, at) => {
                    if (![...alias].some((a) => text.includes(a) && R("\\b" + a + "\\b", "").test(text))) return st;
                    get.lastIndex = 0;
                    const acq = get.exec(text);
                    const rest = acq ? text.slice(0, acq.index) + " ".repeat(acq[0].length) + text.slice(acq.index + acq[0].length) : text;
                    let next = st;
                    if ([...alias].some((a) => jsFates(a, rest, kind)) || immediate.test(rest)) next = new Set([0]);
                    if (acq) {
                        if (next.has(1) && !R("(?:JS_IsUndefined\\s*\\(\\s*" + v + "\\s*\\)|!\\s*" + v + "\\b)\\s*&&", "").test(text)) hit(at + acq.index);
                        next = new Set([1]);
                    }
                    return next;
                },
                cond: (text, st) => {
                    if (flags.has(text.trim())) return [st, new Set([0])];
                    const a = [...alias].find((x) => text.includes(x) && R("\\b" + x + "\\b", "").test(text));
                    return a ? jsCond(a, text, st) : [st, st];
                },
                exit: (text, st, at) => { if (st.has(1)) hit(at); },
            });
            if (leak >= 0) {
                out.push(new Defect("D15", "info", path, lineOf(blank, off + leak),
                    bodyRaw(raw, off + leak, body.slice(leak, leak + 60)),
                    name + ": '" + v + "' still owns a JS value/atom/string on this path (leaves the function or is overwritten without a release)"));
            }
        }
    }
});

check("D16-narrow-cmp", "info", "32-bit cast on one side of a size comparison (64->32 boundary)", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(/\(\s*(?:int|int32_t|uint32_t|unsigned(?:\s+int)?)\s*\)\s*\w+(?:(?:->|\.)\w+)*\s*(?:<=|>=|<(?!<)|>(?!>))|(?<![<>\-])(?:<=|>=|<(?!<)|>(?!>))\s*\(\s*(?:int|int32_t|uint32_t|unsigned(?:\s+int)?)\s*\)\s*\w/g)) {
            out.push(new Defect("D16", "info", path, lineOf(blank, off + m.index),
                bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 50)),
                "narrowed operand in a size comparison: values past 2^31 compare wrong (timestamps, offsets)"));
        }
    }
});

check("D17-comment-marker", "warn", "line comment containing block-comment markers", (path, raw, blank, fns, out) => {
    for (const m of raw.matchAll(/\/\*[\s\S]*?\*\/|\/\/[^\n]*|"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'/g)) {
        if (!m[0].startsWith("//")) continue;
        const tail = m[0].slice(2);
        if (tail.includes("*/") || tail.includes("/*")) {
            out.push(new Defect("D17", "warn", path, lineOf(raw, m.index), pyStrip(m[0]).slice(0, 90),
                "block-comment marker inside a // comment -- often a half-converted docstring"));
        }
    }
});

check("D18-inc-include", "error", "*.inc.c must be #included exactly once project-wide", () => {});

const reEsc = (t) => t.replace(/[.*+?^${}()|[\]\\\/-]/g, "\\$&");

const globRe = (g) => R("^" + g.split("*").map(reEsc).join(".*") + "$", "");

function stripShellComments(text) {
    return text.split("\n").map((line) => {
        let q = "";
        for (let i = 0; i < line.length; i++) {
            const c = line[i];
            if (c === "\\") i++;
            else if (q) { if (c === q) q = ""; }
            else if (c === "'" || c === '"') q = c;
            else if (c === "#" && (i === 0 || /[\s;&|(]/.test(line[i - 1]))) return line.slice(0, i);
        }
        return line;
    }).join("\n");
}

function discoveryCoverage(out, mkText, srcFiles, root) {
    const gated = new Set([...mkText.matchAll(/\$\{x\[@\]\/([^/}]+(?:\\\/[^/}]+)*)\/-\}/g)].map((g) => g[1].replace(/\\\//g, "/")));
    const excl = [];
    for (const fl of mkText.split("\n").filter((l) => l.includes("find src -name '*.c'") || /^\s*local x=\(/.test(l))) {
        const found = [...fl.matchAll(/(?:!|-not)\s+-(name|path)\s+["']?([^"'\s)\\]+)["']?/g), ...fl.matchAll(/-(name|path)\s+["']?([^"'\s)\\]+)["']?\s+-prune\b/g)];
        for (const g of fl.matchAll(/(?:!|-not)\s+\\\(((?:\s*-(?:name|path)\s+["']?[^"'\s)\\]+["']?\s*(?:-o)?)+)\s*\\\)/g))
            found.push(...g[1].matchAll(/-(name|path)\s+["']?([^"'\s)\\]+)["']?/g));
        for (const g of fl.matchAll(/\bgrep\s+(?:-[A-Za-z]*\s+)*-[A-Za-z]*v[A-Za-z]*\s+(?:-e\s+)?["']?([^"'\s|]+)["']?/g)) found.push([g[0], "path", "*" + g[1].replace(/\\/g, "") + "*"]);
        for (const e of found) {
            if (gated.has(e[2]) || e[2] === "*.inc.c" || (e[1] === "path" && /^src\/[^*]+\/\*$/.test(e[2]) && !gated.has(e[2]))) continue;
            excl.push({ kind: e[1], re: globRe(e[2]), pat: e[2] });
        }
    }
    for (const sf of srcFiles) {
        const rel = sf.slice(root.length).replace(/^\/+/, "");
        const hit = excl.find((x) => x.re.test(x.kind === "name" ? basename(sf) : rel));
        if (hit && !mkText.includes(rel)) {
            out.push(new Defect("D19", "error", sf, 1, "", "build.sh's source discovery excludes it (" + hit.pat + ") and nothing builds it by path -- it will silently not be built"));
        }
    }
}

function makefileCoverage(out, mkText, srcFiles, root) {
    if (mkText.includes("find src -name '*.c'")) return discoveryCoverage(out, mkText, srcFiles, root);
    const m =/^ENG_CORE_LIBS="([^"]*)"/m.exec(mkText);
    const coreLibs = new Set(m ? m[1].split(/\s+/).filter(Boolean) : []);
    const mm = /^mod_core_libs\(\)\{\n([\s\S]*?)^\}/m.exec(mkText);
    if (mm && mkText.includes('for l in $(mod_core_libs "$1"); do _dir_objs "core/$l"')) {
        for (const lm of mm[1].matchAll(/^\s+[\w-]+\) printf '%s' "([^"]*)" ;;$/gm))
            for (const l of lm[1].split(/\s+/).filter(Boolean)) coreLibs.add(l);
    }
    const discoversModules = mkText.includes('_dir_objs "modules/$1"');
    for (const sf of srcFiles) {
        const rel = sf;
        let dm = /\/src\/core\/([^/]+)\/[^/]+\.c$/.exec(rel) || /\/src\/core\/dyn-([^/]+)\.c$/.exec(rel);
        if (dm && coreLibs.has(dm[1])) continue;
        if (/\/src\/builtins\/[^/]+\.c$/.test(rel) && mkText.includes("_dir_objs builtins")) continue;
        dm = /\/src\/modules\/([^/]+)\/[^/]+\.c$/.exec(rel);
        if (dm && discoversModules && R("\\b" + reEsc(dm[1]) + "\\b", "").test(mkText)) continue;
        const stem = basename(sf).slice(0, -2);
        if (dm || /\/src\/core\/[^/]+\//.test(rel) || !R("\\b" + reEsc(stem) + "\\b", "").test(mkText)) {
            out.push(new Defect("D19", "error", sf, 1, "", "source file absent from build.sh -- it will silently not be built"));
        }
    }
}
check("D19-build-coverage", "error", "src/*.c the build never compiles. A discovering build.sh (find src -name '*.c'): a file its -name/-path exclusions drop that no switch re-admits and no rule builds by path. A listing build.sh: (agent added a file, forgot the build); src/core/<lib>/*.c needs <lib> in ENG_CORE_LIBS or in a mod_core_libs row (module-only lib), src/modules/<m>/*.c needs module <m> known to build.sh", () => {});

check("D20-error-grammar", "info", "JS_Throw literal without the '<module>.<ctx>:' prefix grammar", (path, raw, blank, fns, out) => {
    if (!NATIVE_SRC.test(path)) return;
    for (const m of raw.matchAll(/JS_Throw\w+\s*\(\s*\w+\s*,\s*"([^"]{12,})"/g)) {
        const s = m[1];
        if (s.includes("%")) continue;
        if (!/^[A-Za-z0-9_ ./<>-]{2,32}:/.test(s)) {
            out.push(new Defect("D20", "info", path, lineOf(blank, m.index), s.slice(0, 80),
                "literal throw without '<module>.<context>:' prefix (docs/ERRORS.md grammar)"));
        }
    }
});

function pyList(arr) {
    return "[" + arr.map(pyRepr).join(", ") + "]";
}

const INC_GUARD = /^\s*(?:#\s*pragma\s+once\b|#\s*ifndef\s+(\w+)\s*\n\s*#\s*define\s+\1\b)/;

function projectChecks(root, out, includesOf, incs) {
    const usersOf = new Map(incs.map((p) => [p, []]));
    for (const [path, incsList] of includesOf) {
        for (const inc of incsList) {
            const near = join(path.slice(0, path.lastIndexOf("/")), inc.replace(/^\.\//, ""));
            let found = usersOf.has(near) ? [near] : null;
            if (!found) found = incs.filter((p) => p.endsWith("/" + inc.replace(/^(?:\.\.?\/)+/, "")));
            for (const p of found) usersOf.get(p).push(path);
        }
    }
    for (const ipath of incs) {
        const users = usersOf.get(ipath);
        if (users.length === 0) {
            out.push(new Defect("D18", "error", ipath, 1, "", "fragment (.inc.c/.inc) included by NOTHING (dead code or a forgotten #include)"));
        } else if (users.length > 1 && ipath.endsWith(".inc.c")) {
            let nonstatic, guarded = false;
            try {
                const frag = readText(ipath, "utf8-replace");
                const fb = blankC(frag);
                nonstatic = findFunctions(fb, frag).filter((f) => !f[4]).map((f) => f[0]);
                guarded = INC_GUARD.test(fb);
            } catch (e) {
                nonstatic = ["?"];
            }
            if (guarded && !nonstatic.length) continue;
            const sev = nonstatic.length ? "error" : "info";
            out.push(new Defect("D18", sev, ipath, 1, "", ".inc.c fragment included by " + users.length + " files " + pyList(users) +
                " (" + (nonstatic.length ? "non-static symbols: duplicate at link" : "all-static: legal duplication, two copies to keep in sync") + ")"));
        }
    }
    let mk = null;
    for (const mkName of ["build.sh", "Makefile"]) {
        const p = join(root, mkName);
        if (exists(p)) {
            mk = p;
            break;
        }
    }
    if (mk !== null) {
        const mkText = stripShellComments(readText(mk, "utf8-replace"));
        const srcFiles = [...scanFiles(root)].filter((p) => p.includes("/src/") && p.endsWith(".c") && !p.endsWith(".inc.c"));
        makefileCoverage(out, mkText, srcFiles, root);
    }
    headerStaticAddrTaken(out, [...scanFiles(root)].filter((p) => p.includes("/src/")));
}


const BARE_BEFORE = /(=|return|if|while|for|&&|\|\||,)\s*$|=\s*$/;
function bareStatement(body, fnameRe) {
    const hits = [];
    for (const m of body.matchAll(fnameRe)) {
        const before = pyStrip(body.slice(Math.max(0, m.index - 40), m.index));
        if (BARE_BEFORE.test(before)) continue;
        const stmt = body.slice(Math.max(body.lastIndexOf(";", m.index), body.lastIndexOf("{", m.index), body.lastIndexOf("}", m.index)) + 1, m.index);
        if (/(?:->|\.)\s*$/.test(stmt) || /(?<![=!<>])=(?!=)/.test(stmt.replace(/\([^()]*\)/g, ""))) continue;
        const mEnd = m.index + m[0].length;
        let j = mEnd - 1;
        if (j >= 0 && body[j] === "(") {
            j = closeParen(body, mEnd);
            let k = j;
            while (k < body.length && " \t\r\n".includes(body[k])) k++;
            if (k < body.length && body[k] === ";") hits.push(m);
        }
    }
    return hits;
}

function headerStaticAddrTaken(out, files) {
    const texts = new Map();
    for (const p of files) {
        try {
            texts.set(p, readText(p, "utf8-replace"));
        } catch (e) {}
    }
    const staticMacros = new Set(["static"]);
    for (const t of texts.values()) for (const m of t.matchAll(/^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+(?:\w+[ \t]+)*static\b/gm)) staticMacros.add(m[1]);
    const staticWord = new RegExp("\\b(?:" + [...staticMacros].join("|") + ")\\b");
    const hdrStatic = new Map();
    for (const [p, hraw] of texts) {
        if (!p.endsWith(".h") || !staticWord.test(hraw)) continue;
        const hblank = blankC(hraw);
        for (const f of findFunctions(hblank, hraw)) {
            if (!f[4] && !staticWord.test(f[1])) continue;
            if (!hdrStatic.has(f[0])) hdrStatic.set(f[0], []);
            hdrStatic.get(f[0]).push([p, f[2]]);
        }
    }
    if (!hdrStatic.size) return;
    const pairs = [["Remove", "Add"], ["remove", "add"], ["Unregister", "Register"], ["unregister", "register"],
        ["Deregister", "Register"], ["deregister", "register"], ["Unsubscribe", "Subscribe"], ["unsubscribe", "subscribe"],
        ["Unhook", "Hook"], ["unhook", "hook"], ["Detach", "Attach"], ["detach", "attach"],
        ["Unwatch", "Watch"], ["unwatch", "watch"], ["_off", "_on"], ["Off", "On"], ["_del", "_add"], ["Delete", "Add"]];
    const rmPat = new RegExp("\\b(\\w*(?:" + pairs.map((x) => x[0]).join("|") + ")\\w*)\\s*\\(([^;{}]*)\\)", "gd");
    const alltext = [...texts.values()].join("\n");
    const byBase = new Map();
    for (const p of texts.keys()) {
        if (!byBase.has(basename(p))) byBase.set(basename(p), []);
        byBase.get(basename(p)).push(p);
    }
    const direct = new Map();
    const incsOf = (p) => {
        if (!direct.has(p)) direct.set(p, [...texts.get(p).matchAll(INCLUDE_RE)].map((m) => basename(m[1])));
        return direct.get(p);
    };
    for (const [p, fraw] of texts) {
        if (!(fraw.match(/\b[A-Za-z_]\w*\b/g) || []).some((w) => hdrStatic.has(w))) continue;
        const fblank = blankC(fraw);
        const seen = new Set([basename(p)]), queue = [p];
        while (queue.length) {
            for (const b of incsOf(queue.pop())) {
                if (seen.has(b)) continue;
                seen.add(b);
                queue.push(...(byBase.get(b) || []));
            }
        }
        const visible = (name) => hdrStatic.get(name).find(([hp]) => seen.has(basename(hp)));
        const alias = new Map();
        for (const m of fblank.matchAll(/=\s*(?:\([^()=;]*(?:\([^()=;]*\))?[^()=;]*\)\s*)?&?\s*\b([A-Za-z_]\w*)\s*(?=[;,])/g)) {
            if (!hdrStatic.has(m[1]) || /[=!<>+\-*\/%&|^]/.test(fblank[m.index - 1] || "")) continue;
            const lhs = /(?<![\w>.])([A-Za-z_]\w*)\s*$/.exec(fblank.slice(Math.max(0, m.index - 80), m.index));
            if (lhs && !hdrStatic.has(lhs[1])) alias.set(lhs[1], m[1]);
        }
        const hits = [];
        for (const m of fblank.matchAll(/(?<![=!<>])([=!]=)(?!=)/g)) {
            const right = /^[=!]=\s*(?:\(\s*[\w\s*]+\)\s*)*&?\s*\b([A-Za-z_]\w*)\b(?!\s*\()/d.exec(fblank.slice(m.index, m.index + 160));
            if (right && hdrStatic.has(right[1])) hits.push([m.index + right.indices[1][0], right[1]]);
            const from = Math.max(0, m.index - 160);
            const left = /(?<![\w>.])([A-Za-z_]\w*)\b\s*\)?\s*$/d.exec(fblank.slice(from, m.index));
            if (left && hdrStatic.has(left[1])) hits.push([from + left.indices[1][0], left[1]]);
        }
        for (const m of fblank.matchAll(rmPat)) {
            const callee = m[1];
            const adds = new Set();
            for (const [r, a] of pairs) if (callee.includes(r)) adds.add(callee.replace(r, a));
            adds.delete(callee);
            const argOff = m.indices[2][0];
            for (const a of m[2].matchAll(/(?:^|,)\s*(?:\(\s*[\w\s*]+\)\s*)*&?\s*([A-Za-z_]\w*)\s*(?=,|$)/gd)) {
                const name = alias.get(a[1]) || a[1];
                if (!hdrStatic.has(name)) continue;
                const hit = [...adds].some((ad) => alltext.includes(ad) && new RegExp("\\b" + reEsc(ad) + "\\s*\\([^;{}]*\\b" + reEsc(name) + "\\b").test(alltext));
                if (hit) hits.push([argOff + a.indices[1][0], name]);
            }
        }
        if (!hits.length) continue;
        const fns = findFunctions(fblank, fraw);
        for (const [pos, name] of hits) {
            const at = visible(name);
            if (!at) continue;
            if (/(?:->|\.)\s*$/.test(fblank.slice(Math.max(0, pos - 8), pos))) continue;
            const ln = lineOf(fblank, pos);
            const f = fns.find((x) => x[2] <= ln && ln <= x[3]);
            if (f && R("(?:\\b(?!return\\b|case\\b|sizeof\\b)[A-Za-z_]\\w*[\\s*]+)" + name + "\\s*(?:[,);=\\[])", "").test(f[1] + " ;" + f[6]) && f[0] !== name) continue;
            const [hp, hl] = at;
            out.push(new Defect("D46", "error", p, ln, name,
                name + " is compared or removed by address, but it is a static function defined in a header (" + basename(hp) + ":" + hl +
                "): each TU gets its own copy, so a pointer registered in one file never matches one removed or compared in another -- define it once in a .c"));
        }
    }
}
check("D46-header-static-identity", "error", "a static function defined in a header is compared or removed by address: every TU has its own copy, so the identity never matches", () => {});

const D21_FNS = "js_mallocz?(?:_rt)?|js_realloc(?:2|_rt)?|malloc|calloc|realloc|reallocf|aligned_alloc|posix_memalign|alloca";
const D21_CONST = /^(?:\d\w*|[A-Z_][A-Z0-9_]*)$/;
function d21Unsafe(expr) {
    let e = blankSizeof(expr);
    const sized = e !== expr;
    if (sized) e = expr.replace(/\bsizeof\s*(?:\((?:[^()]|\([^()]*\))*\)|\**\s*[\w.>-]+(?:\[[^\]]*\])*)/g, "\u0001").replace(/\*\s*\u0001|\u0001\s*\*/g, " ").replace(/\u0001/g, " ");
    const plain = e.replace(/\(\s*(?:size_t|uint64_t|uint32_t|int|unsigned)\s*\)/g, "");
    for (const m of plain.matchAll(/([\w\])]+)\s*(\*|<<)\s*(?=([\w(]+))/g)) {
        const l = m[1], r = m[3];
        const scaled = /\/\s*$/.test(plain.slice(0, m.index));
        if (m[2] === "<<" ? D21_CONST.test(l) : scaled ? D21_CONST.test(l) && l === r : sized ? D21_CONST.test(l) || D21_CONST.test(r) : D21_CONST.test(l) && D21_CONST.test(r)) continue;
        return true;
    }
    return false;
}
check("D21-alloc-arith-overflow", "warn", "malloc(a * b): allocation size is unchecked arithmetic (CWE-190)", (path, raw, blank, fns, out) => {
    const spans = fns.map((f) => [f[1], f[6], f[7]]);
    for (const m of blank.matchAll(/^[ \t]*#[ \t]*define[ \t]+\w+\([^()]*\)((?:[^\n]*\\[ \t\r]*\n)*[^\n]*)/gm)) spans.push(["", m[1], m.index + m[0].length - m[1].length]);
    const products = new Map();
    for (const [name, , , , , , body] of fns) {
        const one = /^\{\s*return\s+([^;{}]+);\s*\}$/.exec(body);
        if (one && d21Unsafe(one[1])) products.set(name, one[1]);
    }
    for (const [sig, body, off] of spans) {
        for (const m of body.matchAll(R("(?<!\\w)(?:__builtin_)?(" + D21_FNS + ")\\s*\\("))) {
            const mEnd = m.index + m[0].length;
            const j = closeParen(body, mEnd);
            const args = splitTopArgs(body.slice(mEnd, j - 1)).map((x) => pyStrip(x));
            if (!args.length) continue;
            const exprs = m[1] === "calloc" ? args : [args[args.length - 1]];
            for (let expr of exprs) {
                let head = body.slice(0, m.index), pre = false, after = "", size = "";
                if (/^[A-Za-z_]\w*$/.test(expr)) {
                    const as = [...head.matchAll(R("(?<![\\w.>])" + expr + "\\s*=(?!=)\\s*([^;{}]+);", "g"))].pop();
                    if (!as) continue;
                    size = expr;
                    after = body.slice(as.index, m.index);
                    expr = pyStrip(as[1]);
                    for (const x of after.matchAll(R("(?<![\\w.>])" + size + "\\s*\\*=\\s*([^;{}]+);", "g"))) if (!D21_CONST.test(x[1].trim())) expr = "(" + expr + ") * " + x[1].trim();
                    if (/\b\w+\s*\(/.test(blankSizeof(expr))) continue;
                    head = head.slice(0, as.index);
                    pre = true;
                }
                const via = /^([A-Za-z_]\w*)\s*\(/.exec(expr);
                if (via && products.has(via[1])) expr = products.get(via[1]);
                if (!d21Unsafe(expr) || /SIZE_MAX|size_max/.test(body.slice(mEnd, j))) continue;
                if (pre && /SIZE_MAX|size_max|__builtin_\w*overflow|ckd_(?:mul|add)/.test(head)) continue;
                emit(out, new Defect("D21", "warn", path, lineOf(blank, off + m.index),
                    bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 70)),
                    "allocation size is a product of two values with no overflow guard on the statement"),
                    { expr: d31Norm(expr), cexpr: expr.replace(/\s+/g, ""), head, sig, after, size,
                        stmt: body.slice(Math.max(body.lastIndexOf(";", m.index), body.lastIndexOf("{", m.index), body.lastIndexOf("}", m.index)) + 1, m.index) });
                break;
            }
        }
    }
});

function d21Factors(e) {
    const ids = new Set();
    for (const t of blankSizeof(e).matchAll(/(?:\b[A-Za-z_]\w*(?:(?:->|\.)\w+)*)/g)) if (!/^(?:sizeof|size_t|u?int(?:8|16|32|64)_t|int|unsigned|[A-Z][A-Z0-9_]*)$/.test(t[0])) ids.add(t[0]);
    return [...ids];
}
stage("D21", "constant-size", (c) => d21Factors(c.expr).length === 0);
stage("D21", "bounded-operand", (c) => {
    const h = c.head.replace(/\s+/g, "");
    const fs = d21Factors(c.expr);
    if (!fs.length) return false;
    if (fs.some((v) => R("if\\([^;{]*SIZE_MAX[^;{]*\\b" + reEscape(v) + "\\b|if\\([^;{]*\\b" + reEscape(v) + "\\b[^;{]*SIZE_MAX", "").test(h))) return true;
    return fs.every((v) => {
        const q = reEscape(v);
        return R("if\\([^;{]*(?:\\b" + q + ">=?(?![>=])|<=?" + q + "\\b)[^;{]*\\)(?:\\{(?:[^{}]*;)?)?(?:return|goto|break|continue)", "").test(h) ||
            R("if\\(" + q + ">=?\\w+\\)\\{?" + q + "=\\w+;", "").test(h) ||
            R("(?:size_mul_overflows|dyn_size_mul|__builtin_mul_overflow)\\([^;]*\\b" + q + "\\b", "").test(h);
    });
});
const D21_CAP = /^(?:[A-Z][A-Z0-9_]*|\d+u?)$/;
stage("D21", "divided-limit", (c) => {
    const fs = d21Factors(c.expr);
    if (!fs.length) return false;
    const max = "(?:SIZE_MAX|\\(\\s*size_t\\s*\\)\\s*-\\s*1)";
    const name = "((?<![\\w.>])[A-Za-z_]\\w*(?:(?:->|\\.)\\w+)*)";
    if (fs.length === 1 && R("(?<![\\w.>])" + reEscape(fs[0]) + "\\s*<=?\\s*\\(?\\s*" + max + "[^;{}]*\\?", "").test(c.stmt)) return true;
    for (const m of c.head.matchAll(R("\\bif\\s*\\((?:[^;{}]*\\|\\|)?\\s*" + name + "\\s*>=?\\s*\\(*\\s*" + max + "\\s*/\\s*(?:\\(\\s*size_t\\s*\\)\\s*)?(\\w+(?:(?:->|\\.)\\w+)*)[^;{}]*\\)\\s*(?:\\{(?:[^{}]*;)?\\s*)?(?:return|goto|break|continue)", "g"))) {
        if (fs.includes(m[1]) && fs.every((v) => v === m[1] || v === m[2])) return true;
    }
    return false;
});
stage("D21", "wrap-checked-double", (c) => {
    const m = /^\(?([\w.>-]+?)(?:<<1|\*2)\)?$/.exec(c.expr);
    if (!m || !c.size) return false;
    const after = c.after.replace(/\s+/g, "");
    return R("if\\((?:[^;{}]*\\|\\|)?" + c.size + "<=?" + reEscape(m[1]) + "(?![\\w.>])[^;{}]*\\)(?:\\{(?:[^{}]*;)?)?(?:return|goto|break|continue)", "").test(after) &&
        !R("(?<![\\w.>])" + c.size + "(?:<<=|\\*=|=(?!=))", "").test(after.slice(after.indexOf(";") + 1));
});
stage("D21", "constant-assigned", (c) => {
    const h = c.head.replace(/\s+/g, "");
    const fs = d21Factors(c.expr);
    return fs.length > 0 && fs.every((v) => {
        const rhs = [...h.matchAll(R("(?:^|[;{(,]|\\b[A-Za-z_]\\w*\\**)" + reEscape(v) + "=(?!=)([^;,]+)[;,]", "g"))].map((m) => m[1]);
        if (!rhs.length || fnParams(c.sig).has(v)) return false;
        if (R("\\b" + reEscape(v) + "(?:\\+\\+|--|[-+*/|&^]=)|(?:\\+\\+|--|&)" + reEscape(v) + "\\b", "").test(h)) return false;
        return rhs.every((r) => {
            if (D21_CAP.test(r)) return true;
            const t = /^\(?(\w+)(<=?|>=?)(\w+)\)?\?(\w+):(\w+)$/.exec(r);
            if (!t) return false;
            const cap = D21_CAP.test(t[3]) ? t[3] : D21_CAP.test(t[1]) ? t[1] : null;
            return !!cap && (t[4] === cap || t[5] === cap) && (t[4] === cap) === (t[2][0] === (cap === t[3] ? ">" : "<"));
        });
    });
});
const D21_NARROW = "(?:const\\s+)?(?:u?int(?:8|16|32)_t|int|unsigned(?:\\s+(?:int|short))?|short)";
stage("D21", "narrow-operand", (c) => {
    const fs = d21Factors(c.expr);
    const decl = c.sig + ";" + c.head;
    return fs.length === 1 && /^\(?(?:\w+\*\d{1,5}|\d{1,5}\*\w+)\)?$/.test(c.expr) &&
        R("\\b(?:u?int(?:8|16)_t|u?char|unsigned\\s+(?:char|short)|short)\\s+(?:[^;(){}]*,\\s*)?" + reEscape(fs[0]) + "\\s*[,;=)]", "").test(decl);
});
stage("D21", "widened-32bit", (c) => {
    const terms = d31Split(c.cexpr).join("").split(/(?<=.)(?=[-+](?![>]))/);
    const all = [];
    for (let t of terms) {
        t = t.replace(/^[-+]/, "");
        const fac = t.split("*");
        const vars = fac.map((x) => x.replace(/^\((?:size_t|uint64_t)\)/, "")).filter((x) => !D21_CAP.test(x));
        if (fac.length > 2 || (fac.length === 2 && !/^\((?:size_t|uint64_t)\)/.test(t))) return false;
        if (!vars.every((x) => /^\w+$/.test(x))) return false;
        all.push(...vars);
    }
    const decl = c.sig + ";" + c.head;
    return all.length > 0 && terms.length <= 3 && all.every((v) => R("\\b" + D21_NARROW + "\\s+(?:[^;(){}]*,\\s*)?\\**\\s*" + v + "\\s*[,;=)\\[]", "").test(decl));
});

function d22Root(a) {
    let t = a.replace(/\s+/g, " ").trim();
    for (;;) {
        const u = t.replace(/^\((?:const |volatile |struct |unsigned |signed )*\w+(?: \w+)*\s*\**\s*\)\s*/, "").replace(/^&\s*/, "");
        if (u === t) break;
        t = u;
    }
    if (t.startsWith("(")) {
        const k = closeParen(t, 1);
        return d22Root(t.slice(1, k - 1));
    }
    const m = /^[A-Za-z_]\w*(?:\s*(?:\[[^\]]*\]|\((?:[^()]|\([^()]*\))*\)|(?:->|\.)\s*[A-Za-z_]\w*))*/.exec(t);
    if (!m) return null;
    const ids = [...m[0].replace(/\[[^\]]*\]|\((?:[^()]|\([^()]*\))*\)/g, "").matchAll(/[A-Za-z_]\w*/g)];
    return ids.length ? ids[ids.length - 1][0] : null;
}

var D22_HDR = new Map();
function d22Headers(path, text, depth, seen) {
    const dir = path.replace(/[^/]*$/, "");
    for (const m of text.matchAll(/^\s*#\s*include\s+"([^"]+)"/gm)) {
        for (const c of [dir + m[1], "src/" + m[1], "src/core/" + m[1]]) {
            const p = c.replace(/\/\.\//g, "/");
            if (seen.has(p)) break;
            if (!isfile(p)) continue;
            seen.add(p);
            if (!D22_HDR.has(p)) D22_HDR.set(p, readText(p));
            if (depth < 3) d22Headers(p, D22_HDR.get(p), depth + 1, seen);
            break;
        }
    }
    return seen;
}
function d22Scope(path, raw) {
    const seen = d22Headers(path, raw, 0, new Set());
    if (/\.inc\.c$/.test(path)) for (const h of ["src/engine-internal.h", "src/engine-shared.h", "src/quickjs.h"]) if (isfile(h)) d22Headers(h, "#include \"" + h.slice(4) + "\"", 0, seen) && seen.add(h);
    return [blankC(raw), ...[...seen].map((p) => blankC(D22_HDR.get(p) || (D22_HDR.set(p, readText(p)), D22_HDR.get(p))))].join("\n");
}

const D22_CALL = /(?<![\w.>])(?:__builtin_(?:___)?)?(memcpy|memmove|mempcpy|strcpy|strncpy|memcmp|memset|bzero|explicit_bzero)(?:_chk)?\s*\(/g;
const D22_SIZEOF = /\bsizeof\s*(?:\(\s*((?:(?:struct|union)\s+)?\**\s*[A-Za-z_]\w*(?:\s*(?:->|\.)\s*\w+|\s*\[[^\[\]]*\])*)\s*\)|\s+(\**\s*[A-Za-z_]\w*(?:\s*(?:->|\.)\s*\w+|\s*\[[^\[\]]*\])*))/g;
const D22_RATIO = /\bsizeof\s*\(?\s*([A-Za-z_][\w.>-]*)\s*\)?\s*\/\s*sizeof\s*\(?\s*(?:\*\s*\1\b|\1\s*\[\s*0\s*\])\s*\)?/g;
function d22Path(a) {
    let t = a.trim();
    for (;;) {
        const u = unwrap(t).replace(/^[&*]+\s*/, "");
        if (u === t) break;
        t = u;
    }
    const m = /^[A-Za-z_]\w*(?:\s*(?:\[(?:[^\[\]]|\[[^\[\]]*\])*\]|(?:->|\.)\s*[A-Za-z_]\w*))*/.exec(t);
    return m ? m[0].replace(/\[(?:[^\[\]]|\[[^\[\]]*\])*\]/g, "").replace(/\s+/g, "").replace(/->/g, ".") : "";
}
const d22Last = (p) => p.slice(p.lastIndexOf(".") + 1);
check("D22-sizeof-mismatch-copy", "warn", "memcpy/memmove size uses sizeof(X) where X is not either operand", (path, raw, blank, fns, out) => {
    let scope = null;
    const spans = fns.map((f) => [f[1], f[6], f[7]]);
    for (const m of blank.matchAll(/^[ \t]*#[ \t]*define[ \t]+\w+\(([^()]*)\)((?:[^\n]*\\[ \t\r]*\n)*[^\n]*)/gm))
        if (!fns.some((f) => m.index >= f[7] && m.index < f[7] + f[6].length)) spans.push(["(" + m[1] + ")", m[2], m.index + m[0].length - m[2].length]);
    for (const [sig, body, off] of spans) {
        for (const m of body.matchAll(D22_CALL)) {
            const mEnd = m.index + m[0].length;
            const j = closeParen(body, mEnd);
            const args = splitTopArgs(body.slice(mEnd, j - 1));
            const zero = /bzero$/.test(m[1]), one = zero || m[1] === "memset";
            const size = args[zero ? 1 : 2];
            if (size === undefined || m[1] === "strcpy") continue;
            const operands = args.slice(0, one ? 1 : 2);
            const paths = operands.map(d22Path).filter((p) => p);
            const roots = operands.map((a) => d22Root(a.replace(/^\s*\*+/, ""))).filter((r) => r);
            for (const q of paths.filter((p) => /^\w+$/.test(p))) {
                for (const a of body.matchAll(R("(?<![\\w.>])" + q + "\\s*=(?!=)\\s*([^;,(){}]+)[;,]|([A-Za-z_]\\w*(?:\\s*(?:->|\\.)\\s*\\w+)+)\\s*=(?!=)\\s*" + q + "\\s*;", "g"))) {
                    const other = d22Path(a[1] || a[2]);
                    if (other && other.includes(".")) paths.push(other);
                }
            }
            for (const found of size.replace(D22_RATIO, "1").matchAll(D22_SIZEOF)) {
                const text = (found[1] || found[2]).replace(/\s+(?=[\[.>-])|(?<=[*.>\[-])\s+/g, "").trim();
                const agg = /^(?:struct|union)\s+(\w+)$/.exec(text);
                const bare = agg ? agg[1] : /^\**(\w+)$/.test(text) ? text.replace(/^\*+/, "") : null;
                let name = null, ctx = null;
                if (bare !== null) {
                    if (!agg && m[1] === "memset" && text[0] !== "*") continue;
                    const named = (r) => R("(?:^|[(,;{])\\s*(?:const\\s+|static\\s+|unsigned\\s+|struct\\s+)*\\w+[\\s*]+" + r + "\\s*(?:\\[[^\\]]*\\]\\s*)?[,;=)]", "").test(sig + " " + body);
                    const shadow = !agg && text[0] !== "*" && roots.includes(bare) && !paths.includes(bare) && paths.every((p) => d22Last(p) !== bare || p.includes(".")) && named(bare);
                    if (bare === "struct" || roots.includes(bare) && !shadow) continue;
                    name = bare;
                    if (!shadow) ctx = { T: bare, roots, head: body.slice(0, m.index), bases: operands.map((x) => (/^&\s*(\w+)\s*->\s*\w+\s*\+\s*1$/.exec(x.replace(/\s+/g, " ")) || [])[1]).filter((x) => x), scope: () => scope || (scope = d22Scope(path, raw)) };
                } else {
                    const P = d22Path(text);
                    if (!P || paths.some((Q) => Q === P || Q.startsWith(P + ".") || P.startsWith(Q + ".") || P.includes(".") && Q.includes(".") && d22Last(Q) === d22Last(P))) continue;
                    name = text;
                }
                const d = new Defect("D22", "warn", path, lineOf(blank, off + m.index),
                    bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 70)),
                    "size arg is sizeof(" + name + ") but neither operand is " + name + " -- copying the wrong object's size");
                if (ctx) emit(out, d, ctx); else out.push(d);
            }
        }
    }
});

const D22_DECL = new Map();
function d22Declared(T, r, text) {
    const key = T + " " + r;
    let memo = D22_DECL.get(text);
    if (!memo) D22_DECL.set(text, memo = new Map());
    if (memo.has(key)) return memo.get(key);
    const tre = R("\\b" + T + "(?=[\\s*])", "");
    let hit = false;
    for (const m of text.matchAll(R("\\b" + r + "\\b(?=\\s*[\\[;,=)(])", "g"))) {
        let k = m.index - 1;
        while (k >= 0 && !";{}(".includes(text[k]) && m.index - k < 240) k--;
        const seg = text.slice(k + 1, m.index);
        const piece = k >= 0 && text[k] === "(" ? seg.slice(seg.lastIndexOf(",") + 1) : seg;
        if (!piece.includes("=") && tre.test(piece)) { hit = true; break; }
    }
    memo.set(key, hit);
    return hit;
}
stage("D22", "declared-element-type", (c) => c.roots.some((r) => d22Declared(c.T, r, c.scope())));
stage("D22", "allocated-as-type", (c) => c.roots.some((r) => R("\\b" + r + "\\s*=\\s*(?:\\([^()]*\\)\\s*)?\\w*(?:alloc|ALLOC)\\w*\\s*\\([^;]*\\bsizeof\\s*\\(\\s*" + c.T + "\\s*\\)", "").test(c.head)));
stage("D22", "past-embedded-header", (c) => c.bases.some((x) => d22Declared(c.T, x, c.scope())));

const REALLOC_CALL = /\b([A-Za-z_]\w*)\s*=(?!=)\s*(?:\(\s*[\w\s]+\*+\s*\)\s*)?(?:[^;=?(){}]*(?:\([^()]*\))?[^;=?(){}]*\?\s*(?:\(\s*[\w\s]+\*+\s*\)\s*)?)?\b((?:__libc_|SDL_|lre_|dyn_\w*?_?|svg_|cr_|fz_|mi_|__)?(?:js_)?(?:realloc|realloc2|realloc_rt|realloc_fn|reallocf|reallocarray))\s*\(/g;

function reallocOld(callee, args) {
    if (/^(?:__libc_|SDL_)?(?:realloc|reallocf|reallocarray)$/.test(callee)) return args[0];
    return args[/^(?:__)?js_realloc/.test(callee) || args.length >= 3 ? 1 : 0];
}

function aliasUses(body, m, callEnd, newv, oldPath) {
    const head = body.slice(0, m.index), uses = [];
    const old = pathRe(oldPath);
    const seen = new Set();
    for (const a of head.matchAll(R("(?<![\\w>.])([A-Za-z_]\\w*)\\s*=(?!=)\\s*(?:\\(\\s*[\\w\\s]+\\*+\\s*\\)\\s*)?(?:&\\s*\\(?\\s*" + old + "\\s*\\[[^;]*|" + old + "(?:\\s*[-+](?![>\\-+=])[^;,]*)?)\\s*(?=[;,)])", "g"))) {
        const x = a[1];
        if (seen.has(x) || x === newv || x === oldPath) continue;
        seen.add(x);
        const after = body.slice(a.index + a[0].length, m.index);
        if (R("(?<![\\w>.])" + x + "\\s*=(?!=)", "").test(after)) continue;
        if (R("(?<![\\w>.])" + x + "\\s*-\\s*" + old, "").test(a[0])) continue;
        const fails = failRanges(body, newv);
        const tail = body.slice(callEnd);
        for (const u of tail.matchAll(R("(?<![\\w>.])" + x + "(?![\\w])", "g"))) {
            if (fails.some(([p, q]) => callEnd + u.index >= p && callEnd + u.index < q)) continue;
            if (/^\s*=(?!=)/.test(tail.slice(u.index + x.length)) && !/\*\s*$/.test(tail.slice(0, u.index))) break;
            uses.push([x, callEnd + u.index]);
            break;
        }
    }
    return uses;
}

function otherArm(body, from, at) {
    for (const g of body.matchAll(/\bgoto\s+(\w+)\s*;/g)) {
        const label = R("(?:^|[;{}])\\s*" + g[1] + "\\s*:(?!:)", "").exec(body);
        if (label && label.index < from) return false;
    }
    for (const { node } of stmtPath(body, from)) {
        if (node.k === "for" || node.k === "while" || node.k === "do") return false;
        if (node.k === "if" && node.b && node.a.at <= from && from < node.a.end && node.b.at <= at && at < node.b.end) return true;
    }
    return false;
}

function unreachableAfter(body, m) {
    const out = [];
    const cond = /=\s*(?:\([^()]*\)\s*)?([A-Za-z_*][\w>.\-]*)\s*\?[^;?]*$/.exec(body.slice(m.index, m.index + m[0].length));
    if (cond) {
        const neg = R("\\bif\\s*\\(\\s*!\\s*" + reEsc(cond[1]) + "(?![\\w>.\\-])\\s*(?=[)&])", "g");
        for (const x of body.matchAll(neg)) {
            const from = closeParen(body, body.indexOf("(", x.index) + 1);
            out.push([x.index, from + d30Loop(body, from).length]);
        }
    }
    return out;
}

check("D23-use-after-realloc", "warn", "old pointer, or a pointer derived from it, used after realloc may have moved the block", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(REALLOC_CALL)) {
            const newv = m[1];
            const open = m.index + m[0].length - 1;
            const callEnd = closeParen(body, open + 1);
            const arg = reallocOld(m[2], splitTopArgs(body.slice(open + 1, callEnd - 1)));
            if (!arg || /^(?:NULL|0|nullptr)$/.test(arg)) continue;
            const op = /^(?:\(\s*[\w\s]+\*+\s*\)\s*)?((?:\*+\s*|\(\s*\*+\s*)?[A-Za-z_]\w*\)?(?:\s*(?:->|\.)\s*\w+|\s*\[[^\]]*\])*)\s*$/.exec(arg);
            if (!op) continue;
            const oldPath = op[1].replace(/[\s()]+/g, "");
            const lp = /((?:[A-Za-z_]\w*(?:\s*\[[^\]]*\])*\s*(?:->|\.)\s*)+)$/.exec(body.slice(Math.max(0, m.index - 80), m.index));
            const stars = /(?:^|[;{}()]|\belse\b)\s*(\*+)\s*$/.exec(body.slice(Math.max(0, m.index - 40), m.index));
            const newPath = ((stars ? stars[1] : "") + (lp ? lp[1] : "") + newv).replace(/\s+/g, "");
            const skip = unreachableAfter(body, m);
            const dead = (at) => skip.some(([a, b]) => at >= a && at < b) || otherArm(body, m.index, at);
            for (const [x, at] of aliasUses(body, m, callEnd, newv, oldPath)) {
                if (dead(at)) continue;
                out.push(new Defect("D23", "warn", path, lineOf(blank, off + at),
                    x + " (derived from " + oldPath + ") used after realloc", "the block may have moved; recompute the pointer from " + newPath));
            }
            const loop = [...body.matchAll(/\b(?:for|while)\s*\(/g)].reverse().find((l) => {
                if (l.index > m.index) return false;
                const from = closeParen(body, l.index + l[0].length);
                return m.index < from + d30Loop(body, from).length;
            });
            if (loop && newPath !== oldPath) {
                const from = closeParen(body, loop.index + loop[0].length), inner = d30Loop(body, from);
                if (!R(pathRe(oldPath) + "\\s*=(?!=)", "").test(inner) && !/\b(?:break|return|goto)\b/.test(inner) && !R("\\b" + oldPath.split(/[\[.>-]/)[0].replace(/\W/g, "") + "\\s*(?:\\+\\+|--|[-+]=)", "").test(inner + loop[0])) {
                    out.push(new Defect("D23", "warn", path, lineOf(blank, off + m.index), oldPath + " reallocated again next iteration",
                        "the loop never stores the moved block back into " + oldPath));
                }
            }
            const re = R(pathRe(oldPath));
            let u;
            const tail = body.slice(callEnd);
            while ((u = re.exec(tail))) {
                if (dead(callEnd + u.index)) continue;
                if (/^\s*[);]/.test(tail.slice(u.index + u[0].length)) && !oldPath.startsWith("*") && !/(?:free|use|\w+_\w+)\s*\(\s*$/.test(tail.slice(Math.max(0, u.index - 40), u.index))) continue;
                emit(out, new Defect("D23", "warn", path, lineOf(blank, off + callEnd + u.index),
                    oldPath + " used after realloc moved it to " + newv, "the old block may be freed; use the new pointer"),
                { body, newv, newPath, oldPath, callEnd, dead });
                break;
            }
        }
    }
});

function pathRe(p) {
    const star = /^\*+/.exec(p);
    const rest = star ? p.slice(star[0].length) : p;
    const joined = rest.split(/(->|\.|\[|\])/).filter(Boolean).map((t) => (/^\w+$/.test(t) ? t : reEsc(t))).join("\\s*");
    return star ? "\\*".repeat(star[0].length) + "\\s*" + joined + "(?![\\w])" : "(?<![\\w>.])" + joined + "(?![\\w])";
}
function failRanges(body, v) {
    const out = [];
    for (const m of body.matchAll(/\bif\s*\(/g)) {
        const ce = closeParen(body, m.index + m[0].length);
        const cond = body.slice(m.index + m[0].length, ce - 1);
        if (!R("!\\s*\\(?\\s*" + v + "\\b|\\b" + v + "\\s*==\\s*(?:NULL|0)\\b|\\bNULL\\s*==\\s*" + v + "\\b", "").test(cond)) continue;
        let k = ce;
        while (k < body.length && " \t\r\n".includes(body[k])) k++;
        let e;
        if (body[k] === "{") {
            let d = 0;
            for (e = k; e < body.length; e++) {
                if (body[e] === "{") d++;
                else if (body[e] === "}" && --d === 0) break;
            }
        } else e = body.indexOf(";", k);
        out.push([m.index, e < 0 ? body.length : e + 1]);
    }
    return out;
}
function d23Use(c, level) {
    const from = c.callEnd;
    const tail = c.body.slice(from);
    const fails = level >= 3 ? failRanges(c.body, c.newv) : [];
    const inFail = (i) => fails.some(([a, b]) => from + i >= a && from + i < b);
    const re = R(level >= 1 ? pathRe(c.oldPath) : "\\b" + c.oldPath.split(/->|\.|\[/)[0] + "\\b");
    let u;
    while ((u = re.exec(tail))) {
        if (inFail(u.index) || c.dead(from + u.index)) continue;
        const after = tail.slice(u.index + u[0].length);
        if (level >= 2 && /^\s*=(?!=)/.test(after)) return -1;
        return u.index;
    }
    return -1;
}
stage("D23", "same-lvalue", (c) => c.newPath === c.oldPath);
stage("D23", "member-path", (c) => d23Use(c, 1) < 0);
stage("D23", "reassigned-before-use", (c) => d23Use(c, 2) < 0);
stage("D23", "failure-branch", (c) => d23Use(c, 3) < 0);

const DECL_CACHE = new Map();
const NOT_DECL_HEAD = /^(?:return|else|goto|case|do|if|while|for|switch|sizeof|break|continue|default|typedef)$/;
const DECL_HEAD = /^\s*((?:(?:static|extern|const|volatile|register|inline|_Thread_local|__thread|thread_local|_Atomic|unsigned|signed|struct|union|enum|_Alignas\s*\([^()]*\))\s+|__attribute__\s*\(\([^()]*(?:\([^()]*\))?[^()]*\)\)\s*)*)([A-Za-z_]\w*)((?:\s+(?:long|int|char|short|double|const|volatile|unsigned))*)(?=\s*\*|\s+[A-Za-z_(])/;
const DECLARATOR = /^\s*((?:\*\s*(?:(?:const|volatile|restrict|__restrict)\b\s*)*)*)([A-Za-z_]\w*)\s*((?:\[(?:[^\[\]]|\[[^\[\]]*\])*\]\s*)*)(?:__attribute__\s*\(\([\s\S]*?\)\)\s*)?(?:=(?!=)([\s\S]*?))?\s*;?\s*$/;
function topParts(s, sep) {
    const out = [];
    let d = 0, from = 0;
    for (let i = 0; i < s.length; i++) {
        const c = s[i];
        if (c === "(" || c === "[" || c === "{") d++;
        else if (c === ")" || c === "]" || c === "}") d--;
        else if (!d && c === sep) { out.push([s.slice(from, i), from]); from = i + 1; }
    }
    out.push([s.slice(from), from]);
    return out;
}
function leaves(body) {
    const out = [];
    const walk = (x) => {
        if (!x) return;
        if (x.list) { for (const y of x.list) walk(y); return; }
        if (x.k === "case" || x.k === "label") return walk(x.body);
        if (x.k === "if") { out.push([x.c, x.cat, "cond"]); walk(x.a); walk(x.b); return; }
        if (x.k === "for") { out.push([x.c.split(";")[0], x.cat, "init"]); walk(x.body); return; }
        if (x.k === "while" || x.k === "switch" || x.k === "do") { walk(x.body); out.push([x.c, x.cat, "cond"]); return; }
        out.push([x.text || "", x.at, "stmt"]);
    };
    walk(parseStmts(body));
    return out;
}
function declText(text) {
    const h = DECL_HEAD.exec(text);
    if (!h || NOT_DECL_HEAD.test(h[2])) return null;
    const isStatic = /\b(?:static|extern|_Thread_local|__thread|thread_local)\b/.test(h[1]) || h[2] === "static";
    const out = [];
    let first = true;
    for (const [part, from] of topParts(text.slice(h[0].length), ",")) {
        const d = DECLARATOR.exec(part);
        if (!d) {
            const fp = /^\s*\**\s*\(\s*\*\s*([A-Za-z_]\w*)/.exec(part);
            if (fp) out.push({ name: fp[1], ptr: true, dims: 0, static: isStatic, type: h[2], init: null, at: h[0].length + from });
            else if (first) return null;
            first = false;
            continue;
        }
        first = false;
        const dims = (d[3].match(/\[/g) || []).length;
        out.push({ name: d[2], ptr: !!d[1], dims, static: isStatic, type: h[2], dim: d[3].replace(/^\s*\[|\]\s*$/g, "").trim(),
            init: d[4] === undefined ? null : d[4].trim(), initAt: d[4] === undefined ? -1 : h[0].length + from + part.indexOf("=") + 1, at: h[0].length + from });
    }
    return out;
}
function declsOf(body) {
    const hit = DECL_CACHE.get(body);
    if (hit) return hit;
    const out = new Map();
    for (const [text] of leaves(body)) {
        const ds = declText(text);
        if (ds) for (const d of ds) if (!out.has(d.name)) out.set(d.name, d);
    }
    if (DECL_CACHE.size >= 512) DECL_CACHE.clear();
    DECL_CACHE.set(body, out);
    return out;
}

const CAST_HEAD = /^\(\s*(?:(?:const|volatile|unsigned|signed|struct|union|enum)\s+)*[A-Za-z_]\w*(?:\s+(?:long|int|char|short|double|const))*(?:\s*\*\s*(?:(?:const|restrict|volatile)\b\s*)?)*\s*\)\s*(?=[\w&(*"'])/;
function unwrap(e) {
    for (;;) {
        e = e.trim();
        if (e[0] !== "(") return e;
        if (closeParen(e, 1) === e.length) { e = e.slice(1, -1); continue; }
        const c = CAST_HEAD.exec(e);
        if (!c) return e;
        e = e.slice(c[0].length);
    }
}
function ternaryAt(e) {
    let d = 0, q = -1, nest = 0;
    for (let i = 0; i < e.length; i++) {
        const c = e[i];
        if (c === "(" || c === "[" || c === "{") d++;
        else if (c === ")" || c === "]" || c === "}") d--;
        else if (!d && c === "?") { if (q < 0) q = i; else nest++; }
        else if (!d && c === ":" && q >= 0) {
            if (nest) { nest--; continue; }
            return [e.slice(0, q), e.slice(q + 1, i), e.slice(i + 1)];
        }
    }
    return null;
}
function sumTerms(e) {
    const out = [];
    let d = 0, from = 0;
    for (let i = 0; i < e.length; i++) {
        const c = e[i];
        if (c === "(" || c === "[" || c === "{") d++;
        else if (c === ")" || c === "]" || c === "}") d--;
        else if (!d && (c === "+" || c === "-") && i > 0 && e[i + 1] !== c && e[i - 1] !== c && !(c === "-" && e[i + 1] === ">")) {
            out.push(e.slice(from, i));
            from = i + 1;
        }
    }
    out.push(e.slice(from));
    return out.map((t) => t.trim()).filter(Boolean);
}
function condAtom(p) {
    const t = unwrap(p);
    const w = /^(?:(?:un)?likely|__builtin_expect)\s*\(/.exec(t);
    return w && closeParen(t, w[0].length) === t.length ? unwrap(topParts(t.slice(w[0].length, -1), ",")[0][0]) : t;
}
const FLAG_LIT = { false: "0", FALSE: "0", true: "1", TRUE: "1", NULL: "0" };
const flagLit = (t) => (t in FLAG_LIT ? FLAG_LIT[t] : /^\d+$/.test(t) ? t : null);
function flagTest(env, p) {
    let m = /^(!?)\s*([A-Za-z_]\w*)$/.exec(p);
    if (m) return env.has("#" + m[2]) ? (env.get("#" + m[2]) !== "0") === (m[1] !== "!") : null;
    m = /^([A-Za-z_]\w*)\s*(==|!=)\s*(\w+)$/.exec(p);
    if (!m || !env.has("#" + m[1]) || flagLit(m[3]) === null) return null;
    return (env.get("#" + m[1]) === flagLit(m[3])) === (m[2] === "==");
}
function condRefine(env, cond, truth) {
    if (!env.size) return env;
    cond = condAtom(cond);
    const parts = [];
    let d = 0, from = 0, and = false, or = false;
    for (let i = 0; i < cond.length; i++) {
        if (cond[i] === "(" || cond[i] === "[") d++;
        else if (cond[i] === ")" || cond[i] === "]") d--;
        else if (!d && (cond[i] === "&" && cond[i + 1] === "&" || cond[i] === "|" && cond[i + 1] === "|")) {
            if (cond[i] === "&") and = true; else or = true;
            parts.push(cond.slice(from, i));
            from = i + 2;
            i++;
        }
    }
    parts.push(cond.slice(from));
    if (and && or || and && !truth || or && truth) return env;
    let out = env;
    for (const part of parts) {
        const p = condAtom(part);
        const known = flagTest(env, p);
        if (known !== null && known !== truth) return null;
        const m = /^\s*([\s\S]+?)\s*(==|!=)\s*([\s\S]+?)\s*$/.exec(p);
        if (!m) continue;
        const same = (m[2] === "==") === truth;
        for (const [a, b] of [[unwrap(m[1]), unwrap(m[3])], [unwrap(m[3]), unwrap(m[1])]]) {
            if (!/^[A-Za-z_]\w*$/.test(a) || !out.has(a)) continue;
            const other = out.has(b) ? out.get(b) : /^&?[A-Za-z_]\w*(?:\s*\[\s*0\s*\])?$/.test(b) ? b.replace(/^&|\s*\[.*$/g, "") : null;
            const mine = out.get(a);
            if (!same && other !== null && mine.replace(/~$/, "") === other.replace(/[~+]$/, "")) {
                if (!mine.endsWith("~") && !/[~+]$/.test(other)) return null;
                out = new Map(out);
                out.delete(a);
            }
            break;
        }
    }
    return out;
}
const COPY_RETURNS_DST = /^(?:strcpy|strncpy|stpcpy|stpncpy|strcat|strncat|memcpy|memmove|memset|mempcpy|__builtin_mem\w+|__builtin_str\w+)$/;
function stackRef(e, X, depth = 0) {
    if (depth > 12) return null;
    const { decls, env, params } = X;
    e = unwrap(e);
    if (!e) return null;
    const rec = (t, en) => (en === null ? null : stackRef(t, en ? { decls, env: en, params } : X, depth + 1));
    const t = ternaryAt(e);
    if (t) return rec(t[1].trim() ? t[1] : t[0], condRefine(env, t[0], true)) || rec(t[2], condRefine(env, t[0], false));
    const commas = topParts(e, ",");
    if (commas.length > 1) return rec(commas[commas.length - 1][0]);
    const braced = (inner) => {
        for (const [part] of topParts(inner, ",")) {
            const r = rec(part.replace(/^\s*(?:\.\s*\w+|\[[^\]]*\])(?:\s*(?:\.\s*\w+|\[[^\]]*\]))*\s*=(?!=)/, ""));
            if (r) return r;
        }
        return null;
    };
    if (e[0] === "{" && e[e.length - 1] === "}") return braced(e.slice(1, -1));
    const lit = /^\(\s*(?:(?:const|struct|union)\s+)*[A-Za-z_]\w*[\s*]*(?:\[[^\]]*\])?\s*\)\s*\{([\s\S]*)\}\s*$/.exec(e);
    if (lit) return braced(lit[1]);
    if (e[0] === "&" && e[1] !== "&") {
        const x = unwrap(e.slice(1));
        if (/^\(\s*[\w\s*]+(?:\[[^\]]*\])?\s*\)\s*\{/.test(x)) return "(literal)";
        const m = /^([A-Za-z_]\w*)\s*([\s\S]*)$/.exec(x);
        if (!m) return null;
        const [, root, rest] = m;
        const d = decls.get(root);
        if (rest.startsWith("->")) return env.get(root) || null;
        if (rest.startsWith("[")) return d && d.dims ? root : env.get(root) || null;
        if (rest && rest[0] !== ".") return null;
        if (rest.includes("->")) return null;
        return d || (!rest && params.has(root) && !params.get(root)) ? root : null;
    }
    const call = /^([A-Za-z_]\w*)\s*\(/.exec(e);
    if (call && closeParen(e, call[0].length) === e.length) {
        if (/^(?:alloca|__builtin_alloca|strdupa|strndupa)$/.test(call[1])) return "(alloca)";
        if (COPY_RETURNS_DST.test(call[1])) return rec(topParts(e.slice(call[0].length, -1), ",")[0][0]);
        return null;
    }
    const terms = sumTerms(e);
    if (terms.length > 1) {
        let found = null, others = 0;
        for (const term of terms) {
            const r = rec(term);
            if (r && !found) { found = r; continue; }
            const u = unwrap(term);
            const d = decls.get(u);
            if (r || env.has(u) || d && (d.ptr || d.dims) || params.get(u)) others++;
        }
        return others ? null : found;
    }
    if (/^[A-Za-z_]\w*$/.test(e)) {
        if (env.has(e)) return env.get(e);
        const d = decls.get(e);
        return d && d.dims && !env.has("^" + e) ? e : null;
    }
    const sub = /^([A-Za-z_]\w*)\s*((?:\[(?:[^\[\]]|\[[^\[\]]*\])*\]\s*)+)$/.exec(e);
    if (sub) {
        const d = decls.get(sub[1]);
        const n = topParts(sub[2].replace(/\]\s*\[/g, "],["), ",").length;
        return d && d.dims > n ? sub[1] : null;
    }
    return null;
}
function paramKinds(sig) {
    const out = new Map();
    for (const name of fnParams(sig)) if (/^\w+$/.test(name)) out.set(name, R("(?:\\*\\s*(?:const\\s+|restrict\\s+)?|\\b)" + name + "\\s*\\[|\\*\\s*(?:const\\s+|restrict\\s+)?" + name + "\\b", "").test(sig));
    return out;
}

const PTR_ASSIGN = /(?<![\w.>\]=!<+\-/%&|^])([A-Za-z_]\w*(?:\s*(?:->|\.)\s*\w+|\s*\[(?:[^\[\]]|\[[^\[\]]*\])*\])*)\s*=(?!=)/g;
function rhsOf(text, from) {
    let d = 0, i = from;
    for (; i < text.length; i++) {
        const c = text[i];
        if (c === "(" || c === "[" || c === "{") d++;
        else if (c === ")" || c === "]" || c === "}") { if (!d) break; d--; }
        else if (!d && (c === ";" || c === ",")) break;
    }
    return text.slice(from, i);
}
const FREE_ARG = new Map([["free", 0], ["realloc", 0], ["reallocf", 0], ["reallocarray", 0], ["cfree", 0],
    ["js_free", 1], ["js_free_rt", 1], ["js_realloc", 1], ["js_realloc_rt", 1], ["js_realloc2", 1]]);
const PTR_CACHE = new Map();
const STATE_CAP = 8;
function capStates(set, dec, enc) {
    if (set.size <= STATE_CAP) return set;
    const groups = new Map();
    for (const s of set) {
        const e = dec(s), sig = [...e].filter(([k]) => k[0] === "f").map((p) => p.join("=")).sort().join(",");
        if (!groups.has(sig)) groups.set(sig, []);
        groups.get(sig).push(s);
    }
    if (groups.size > 1 && groups.size <= STATE_CAP) {
        const out = new Set();
        for (const [sig, list] of groups) {
            const one = [...capStates(new Set(list), dec, enc)];
            if (one.length === 1) { out.add(one[0]); continue; }
            const merged = new Map();
            for (const s of one) for (const [k, v] of dec(s)) if (k[0] === "f" || k[0] !== "v" || one.every((o) => (dec(o).has(k) ? dec(o).get(k) : k.slice(1)) === v)) merged.set(k, v);
            for (const k of [...merged.keys()]) if ((k[0] === "n" || k[0] === "i") && !one.every((o) => dec(o).has(k))) merged.delete(k);
            out.add(enc(merged));
        }
        return out;
    }
    const envs = [...set].map(dec), all = new Map();
    for (const e of envs) for (const [k, v] of e) {
        if (k[0] === "f" && !envs.every((o) => o.get(k) === v)) continue;
        if (k[0] !== "v" || envs.every((o) => (o.has(k) ? o.get(k) : k.slice(1)) === v)) all.set(k, v);
    }
    for (const k of [...all.keys()]) if ((k[0] === "n" || k[0] === "i") && !envs.every((o) => o.has(k))) all.delete(k);
    return new Set([enc(all)]);
}
function ptrFlow(body, raw, sig) {
    const hit = PTR_CACHE.get(body);
    if (hit) return hit;
    const ev = { frees: new Map(), returns: new Map(), stores: new Map() };
    const decls = declsOf(body), params = paramKinds(sig);
    const quick = /(?<!&)&(?![&=])\s*\(?\s*[A-Za-z_(]|\balloca\b|\bstrdupa\b/.test(body) || /=\s*"/.test(raw) || [...decls.values()].some((d) => d.dims);
    if (quick) {
        const enc = (env) => [...env].sort((a, b) => cmpStr(a[0], b[0])).map(([k, v]) => k + "=" + v).join(";");
        const dec = (s) => new Map(s ? s.split(";").map((x) => x.split("=")) : []);
        const flags = new Set();
        for (const m of body.matchAll(/\bif\s*\(\s*!?\s*(?:(?:un)?likely\s*\(\s*!?\s*)?([A-Za-z_]\w*)\s*(?=\)|[!=]=)/g)) {
            const close = closeParen(body, body.indexOf("(", m.index) + 1);
            if (/\b\w*(?:free|realloc)\w*\s*\(/.test(d30Loop(body, close))) flags.add(m[1]);
        }
        const flagRe = flags.size ? new RegExp("(?<![\\w.>])(&\\s*)?(" + [...flags].join("|") + ")(?![\\w\\[.]|->)\\s*(=(?!=)\\s*([\\w]+)?|\\+\\+|--|[-+|&^]=)?", "g") : null;
        const union = (envs) => {
            const all = new Map();
            for (const e of envs) for (const [k, v] of e) if (k[0] !== "#" && !all.has(k)) all.set(k, v.replace(/[~+]?$/, "~"));
            for (const [k, v] of envs[0]) if (k[0] === "#" && envs.every((e) => e.get(k) === v)) all.set(k, v);
            return enc(all);
        };
        const merge = (set) => {
            if (set.size <= STATE_CAP) return set;
            const groups = new Map();
            for (const s of set) {
                const e = dec(s), sig = [...e].filter(([k]) => k[0] === "#").join(";");
                if (!groups.has(sig)) groups.set(sig, []);
                groups.get(sig).push(e);
            }
            return new Set(groups.size <= STATE_CAP * 2 ? [...groups.values()].map(union) : [union([...set].map(dec))]);
        };
        const declStarts = new Map();
        for (const [text, at] of leaves(body)) {
            const ds = declText(text);
            if (ds) declStarts.set(at, ds);
        }
        const note = (map, at, v) => { if (!map.has(at)) map.set(at, v); };
        const flagStep = (text, env) => {
            let next = env;
            for (const m of text.matchAll(flagRe)) {
                if (!m[3] && !(m[1] && /[(,]\s*$/.test(text.slice(Math.max(0, m.index - 40), m.index)))) continue;
                const v = m[3] && m[3][0] === "=" && m[4] && /^\s*[;,)]|^\s*$/.test(text.slice(m.index + m[0].length)) ? flagLit(m[4]) : null;
                if (next === env) next = new Map(env);
                if (v === null) next.delete("#" + m[2]); else next.set("#" + m[2], v);
            }
            return next;
        };
        const exact = (e) => /^&?[A-Za-z_]\w*(?:\s*\[\s*0\s*\])?$/.test(unwrap(e));
        const interior = (e) => !ternaryAt(unwrap(e)) && (sumTerms(unwrap(e)).length > 1 || /^&.*\[\s*[1-9]/.test(unwrap(e)));
        const mark = (v, e) => (v === null || /[~+]$/.test(v) || exact(e) ? v : v + (interior(e) ? "+" : "~"));
        const step = (text, env0, at) => {
            const env = flagRe ? flagStep(text, env0) : env0;
            const X = { decls, env, params };
            const ds = declStarts.get(at);
            for (const m of text.matchAll(/(?<![\w.>])(free|cfree|realloc|reallocf|reallocarray|js_free|js_free_rt|js_realloc|js_realloc_rt|js_realloc2)\s*\(/g)) {
                const args = topParts(text.slice(m.index + m[0].length, closeParen(text, m.index + m[0].length) - 1), ",");
                const arg = args[FREE_ARG.get(m[1])];
                if (!arg) continue;
                const tern = /([A-Za-z_]\w*\s*[!=]=\s*&?[A-Za-z_]\w*)\s*\)?\s*\?\s*(?:[^?:;]*?(:))?[^?:;]*$/.exec(text.slice(Math.max(0, m.index - 120), m.index));
                const here = tern ? condRefine(env, tern[1], !tern[2]) : env;
                if (here === null) continue;
                let root = stackRef(arg[0], tern ? { decls, env: here, params } : X);
                if (root === null && /^[A-Za-z_]\w*$/.test(unwrap(arg[0])) && env.has(unwrap(arg[0]))) root = env.get(unwrap(arg[0]));
                if (root !== null) note(ev.frees, at + m.index, { root: root.replace(/[~+]$/, ""), fn: m[1], arg: arg[0].trim() });
            }
            const ret = /^\s*return\b([\s\S]*?);?\s*$/.exec(text);
            if (ret) {
                const root = stackRef(ret[1], X);
                if (root !== null && !root.startsWith("lit:")) note(ev.returns, at + text.indexOf("return"), { root: root.replace(/[~+]$/, ""), expr: ret[1].trim() });
            }
            let next = env;
            const set = (k, v) => {
                if (v === null ? !next.has(k) : next.get(k) === v) return;
                if (next === env) next = new Map(env);
                if (v === null) next.delete(k); else next.set(k, v);
            };
            for (const m of text.matchAll(/&\s*([A-Za-z_]\w*)\s*(?=[,)])/g))
                if (env.has(m[1]) && /[(,]\s*$/.test(text.slice(Math.max(0, m.index - 40), m.index))) set(m[1], null);
            if (ds) {
                for (const d of ds) {
                    let v = null;
                    const first = decls.get(d.name);
                    if (first && first.dims) set("^" + d.name, d.dims ? null : "1");
                    if (d.init !== null) {
                        const rawInit = raw.slice(at + d.initAt, at + d.initAt + d.init.length + 8).trim();
                        if (d.ptr && !d.dims && rawInit.startsWith("\"")) v = "lit:" + d.name;
                        else if (d.ptr && !d.dims || !d.dims && d.init[0] === "{") v = mark(stackRef(d.init, { decls, env: next, params }), d.init);
                    }
                    set(d.name, v);
                }
                return next;
            }
            for (const m of text.matchAll(PTR_ASSIGN)) {
                const lhs = m[1].replace(/\s+/g, "");
                const rhs = rhsOf(text, m.index + m[0].length);
                const before = text.slice(Math.max(0, m.index - 60), m.index);
                const deref = /(?:^|[;{}(),]|\belse\b)\s*\*+\s*\(?\s*$/.test(before);
                const root = /^\w+/.exec(lhs)[0];
                const Y = { decls, env: next, params };
                const v = stackRef(rhs, Y);
                const d = decls.get(root);
                if (!deref && lhs === root) {
                    if (d && (d.ptr || !d.dims && /^[A-Z]|_t$|^void$/.test(d.type)) || params.get(root)) set(root, mark(v, rhs));
                    if (v !== null && !d && (params.has(root) || R("^(?:static\\s+|extern\\s+|__thread\\s+|_Thread_local\\s+)*(?:(?:const|volatile|struct|union|unsigned)\\s+)*[A-Za-z_]\\w*[\\s*]+(?:[\\w\\s*\\[\\]]+,\\s*\\**)?" + root + "\\s*[\\[=;,]", "m").test(FILE_TEXT)))
                        note(ev.stores, at + m.index, { root: v.replace(/[~+]$/, ""), dst: lhs, end: at + m.index + m[0].length + rhs.length });
                    continue;
                }
                if (v === null) continue;
                let escapes;
                if (deref) escapes = !env.has(root) && !(d && d.dims);
                else if (lhs.includes("->")) escapes = !env.has(root);
                else if (lhs.includes("[")) escapes = !d || d.ptr && !d.dims && !env.has(root) && d.init !== null;
                else escapes = true;
                if (escapes && !v.startsWith("lit:")) note(ev.stores, at + m.index, { root: v.replace(/[~+]$/, ""), dst: deref ? "*" + lhs : lhs, end: at + m.index + m[0].length + rhs.length });
                if (!deref && d && !d.ptr && !d.dims && lhs[root.length] === ".") set(root, v);
            }
            return next;
        };
        const memo = new Map();
        const apply = (st, key, fn) => {
            const out = new Set();
            let same = true;
            for (const s of st) {
                const k = key + "\u0000" + s;
                let t = memo.get(k);
                if (t === undefined) {
                    const env = fn(dec(s));
                    memo.set(k, t = env === null ? null : enc(env));
                }
                if (t !== s) same = false;
                if (t !== null) out.add(t);
            }
            return same && st.size <= STATE_CAP ? st : merge(out);
        };
        const inert = (text, st, at) => !declStarts.has(at) && !/[=&]|\breturn\b|free|realloc|\+\+|--/.test(text);
        const refine = (text, st, truth) => {
            const bare = /^(!?)\s*([A-Za-z_]\w*)$/.exec(condAtom(text));
            const fact = bare && flags.has(bare[2]) ? (bare[1] === "!") !== truth ? "1" : "0" : null;
            if (fact === null && st.size === 1 && st.has("")) return st;
            return apply(st, truth + text, (env) => {
                const out = condRefine(env, text, truth);
                if (out === null || fact === null || out.has("#" + bare[2])) return out;
                return new Map(out).set("#" + bare[2], fact);
            });
        };
        const over = pathWalk(body, {
            start: [""], loops: true,
            stmt: (text, st, at) => (inert(text, st, at) ? st : apply(st, at, (env) => step(text, env, at))),
            cond: (text, st) => [refine(text, st, true), refine(text, st, false)],
            exit: () => {},
        });
        ev.overflow = over;
    }
    if (PTR_CACHE.size >= 256) PTR_CACHE.clear();
    PTR_CACHE.set(body, ev);
    return ev;
}

const FREE1 = /(?<![\w.>])(free|cfree|fclose|close|closedir|pclose|g_free|cJSON_Delete|freeaddrinfo|globfree|regfree|munmap|js_free|js_free_rt|JS_FreeCString|sqlite3_close(?:_v2)?|sqlite3_finalize|sqlite3_free|[A-Za-z]\w*_(?:free|destroy|Delete))\s*\(/g;
const FREE1_ARG2 = /^(?:js_free|js_free_rt|JS_FreeCString)$/;
const FREE1_NOT = /^(?:JS_\w*Free(?:Value|Atom)\w*|JS_FreeContext|JS_FreeRuntime|\w*(?:unref|release|ref_)\w*)$/i;
const NULL_GUARD_RET = /^\s*if\s*\(\s*(?:!\s*\w+|\w+\s*==\s*(?:NULL|0))\s*\)\s*(?:\{\s*)?return\s*;\s*\}?\s*$/;
function fileFreers(blank, fns) {
    const out = new Map();
    for (const [name, sig, , , , , body] of fns) {
        const params = [...fnParams(sig)].map((p) => (/^\w+$/.test(p) ? p : ""));
        const top = parseStmts(body).list[0];
        if (FREE1_NOT.test(name)) continue;
        for (const x of (top && top.list) || []) {
            const xt = body.slice(x.at, x.end || body.indexOf(";", x.at) + 1);
            if (/\breturn\b/.test(xt) && !NULL_GUARD_RET.test(xt)) break;
            if (NULL_GUARD_RET.test(xt)) continue;
            const m = x.k === "" && /^\s*(?:free|fclose|close|closedir)\s*\(\s*([A-Za-z_]\w*)\s*\)\s*;/.exec(x.text);
            if (m && params.includes(m[1]) && !R("\\*\\s*" + m[1] + "\\s*=|\\b" + m[1] + "\\s*=(?!=)", "").test(body)) out.set(name, params.indexOf(m[1]));
        }
    }
    for (const m of blank.matchAll(/^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)\(([^()]*)\)((?:[^\n]*\\[ \t\r]*\n)*[^\n]*)/gm)) {
        const args = m[2].split(",").map((a) => a.trim());
        for (const f of m[3].matchAll(/(?<![\w.>])(?:free|fclose|close|js_free\s*\(\s*\w+\s*,)\s*(?:\(\s*)?\(?\s*(\w+)\s*\)?\s*\)/g)) {
            const i = args.indexOf(f[1]);
            if (i >= 0 && !R("(?<![\\w.>])\\(?\\s*" + f[1] + "\\s*\\)?\\s*=(?!=)", "").test(m[3])) out.set(m[1], i);
        }
    }
    return out;
}
const REF_FREE = "__JS_FreeValueRT|__JS_FreeValue|__JS_FreeAtom|JS_FreeValueRT|JS_FreeValue|JS_FreeAtomRT|JS_FreeAtom";
const REF_NAME = new RegExp("^(?:" + REF_FREE + ")$");
const REF_DUP = /^JS_Dup(?:Value|Atom)(?:RT)?$/;
const FREE24 = new RegExp(FREE1.source.replace("(free|", "(" + REF_FREE + "|JS_FreePropertyEnum|freeifaddrs|iconv_close|free|"), "g");
const refClass = (name) => (name.includes("Atom") ? "A:" : "V:");
function refFreers(blank, fns) {
    const out = new Map(), cls = new Map();
    const call = (text, params) => {
        const m = /^\s*((?:__)?JS_Free(?:Value|Atom)(?:RT)?)\s*\(/.exec(text);
        if (!m) return null;
        const a = splitTopArgs(text.slice(m[0].length, closeParen(text, m[0].length) - 1));
        const i = a.length === 2 ? params.indexOf(unwrap(a[1])) : -1;
        return i < 0 ? null : [m[1], i, params[i]];
    };
    const add = (name, hit, body) => {
        if (!hit || R("(?<![\\w.>])\\(?\\s*" + hit[2] + "\\s*\\)?\\s*=(?!=)|JS_Dup\\w+\\s*\\([^;]*\\b" + hit[2] + "\\b", "").test(body)) return;
        out.set(name, hit[1]);
        cls.set(name, refClass(hit[0]));
    };
    for (const [name, sig, , , , , body] of fns) {
        if (!body.includes("JS_Free")) continue;
        const params = [...fnParams(sig)].map((p) => (/^\w+$/.test(p) ? p : ""));
        const top = parseStmts(body).list[0];
        for (const x of (top && top.list) || []) {
            if (/\breturn\b/.test(body.slice(x.at, x.end || body.indexOf(";", x.at) + 1))) break;
            if (x.k === "") add(name, call(x.text, params), body);
        }
    }
    for (const m of blank.matchAll(/^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)\(([^()]*)\)((?:[^\n]*\\[ \t\r]*\n)*[^\n]*)/gm)) {
        if (!m[3].includes("JS_Free")) continue;
        const params = m[2].split(",").map((a) => a.trim());
        const text = m[3].replace(/\\\r?\n/g, " ").replace(/^\s*(?:do\s*)?\{?/, "");
        add(m[1], call(text, params), m[3]);
    }
    return { at: out, cls };
}
let FILE_ASSIGNS = new Map();
function macroAssigns(blank) {
    const out = new Map();
    for (const m of blank.matchAll(/^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)\(([^()]*)\)((?:[^\n]*\\[ \t\r]*\n)*[^\n]*)/gm)) {
        const params = m[2].split(",").map((a) => a.trim());
        const text = m[3].replace(/\\\r?\n/g, " ");
        const own = new Set([...text.matchAll(/\b(?:JSValue|JSAtom|int|char|void|size_t|uint\d+_t)\s*\**\s*([A-Za-z_]\w*)\s*[=;]/g)].map((d) => d[1]));
        const set = [...text.matchAll(/(?<![\w.>])([A-Za-z_]\w*)\s*=(?!=)/g)].map((a) => a[1]).filter((v) => !own.has(v));
        const filled = [...text.matchAll(/(?<![\w.>])\(?\s*\b([A-Za-z_]\w*)\s*\)?\s*=(?!=)/g)].map((a) => params.indexOf(a[1])).filter((i) => i >= 0);
        const names = set.filter((v) => !params.includes(v));
        if (names.length || filled.length) out.set(m[1], { names: [...new Set(names)], at: [...new Set(filled)] });
    }
    return out;
}
function doubleFrees(body, sig, freers, refs) {
    const hits = new Map();
    const helpers = [...new Set([...freers.keys(), ...refs.at.keys()])];
    const sites = [...body.matchAll(FREE24)].length + (helpers.length ? [...body.matchAll(R("(?<![\\w.>])(?:" + helpers.join("|") + ")\\s*\\(", "g"))].length : 0);
    if (!sites || sites === 1 && !/\b(?:for|while|goto|do)\b/.test(body) && !refs.at.size && !gotoTargets(body).length) return hits;
    const own2 = helpers.length ? "|(?<![\\w.>])(" + helpers.join("|") + ")\\s*\\(" : "";
    const decls = declsOf(body), params = fnParams(sig);
    const local = (n) => params.has(n) || decls.has(n) && !decls.get(n).static;
    const taken = (n) => R("(?<![&\\w)\\]]\\s?)&\\s*(?!&)" + n + "(?!\\w)", "").test(body);
    const clobbered = (key, args) => {
        const base = (/[A-Za-z_]\w*/.exec(key) || [""])[0];
        if (key === base) return !local(base) || taken(base);
        return !local(base) || args.some((a) => unwrap(a).replace(/^&\s*/, "") === base);
    };
    const EVENT = R(FREE24.source + own2 + "|(?<![\\w.>])(dup[23])\\s*\\(|(?<![\\w.>\\]=!<+\\-*/%&|^])(\\**\\s*[A-Za-z_]\\w*(?:\\s*(?:->|\\.)\\s*\\w+|\\s*\\[(?:[^\\[\\]]|\\[[^\\[\\]]*\\])*\\])*)\\s*(=(?!=)|\\+\\+|--|\\+=|-=|\\|=|&=|\\^=|<<=|>>=|\\*=|\\/=|%=)|(\\+\\+|--)\\s*([A-Za-z_]\\w*)|&\\s*(?!&)([A-Za-z_]\\w*)|(?<![\\w.>])(?!(?:if|while|for|switch|return|sizeof)\\b)([A-Za-z_]\\w*)\\s*\\(", "g");
    const seenCond = new Map();
    for (const c of body.matchAll(/\bif\s*\(\s*!?\s*([A-Za-z_]\w*(?:(?:->|\.)\w+)*)\s*\)/g)) seenCond.set(c[1], (seenCond.get(c[1]) || 0) + 1);
    const dec = (s) => new Map(s ? s.split("\u0001").map((x) => x.split("\u0002")) : []);
    const enc = (m) => [...m].map(([k, v]) => k + "\u0002" + v).sort().join("\u0001");
    const mentions = (key, name) => R("(?<![\\w>.])(?<!->)" + name + "\\b", "").test(key);
    const looped = new Set();
    for (const c of body.matchAll(/\bwhile\s*\(\s*([A-Za-z_]\w*(?:(?:->|\.)\w+)*)\s*\)/g)) looped.add(c[1]);
    const step = (text, st, at) => {
        const head = /^\s*([A-Za-z_]\w*)\s*\(/.exec(text);
        if (head && FILE_JUMPS.has(head[1])) return null;
        const m = new Map(st);
        const tok = (k) => m.has("v" + k) ? m.get("v" + k) : k;
        const keys = () => [...m.keys()].filter((k) => k[0] === "v").map((k) => k.slice(1));
        const marks = (t) => [...m.keys()].filter((k) => k[0] === "!" && k.slice(k.lastIndexOf(":") + 1) === (k.includes(":") ? t : "!" + t));
        const drop = (k) => {
            const t = tok(k);
            m.delete("v" + k);
            const others = keys().filter((o) => o !== k && tok(o) === t);
            for (const mark of marks(t)) {
                if (t === k && others.length) m.set(mark.slice(0, mark.length - t.length) + "=" + others[0], "1");
                if (t === k || !others.length) m.delete(mark);
            }
            if (t === k && others.length) for (const o of others) m.set("v" + o, "=" + others[0]);
            if (t === k && others.length && m.has("+" + t)) m.set("+=" + others[0], m.get("+" + t));
            if (t === k || !others.length) m.delete("+" + t);
        };
        const credit = (key) => {
            const t = tok(key);
            m.set("v" + key, t);
            if (m.has("!V:" + t) || m.has("!A:" + t)) { m.delete("!V:" + t); m.delete("!A:" + t); return; }
            m.set("+" + t, String(Math.min(3, (+m.get("+" + t) || 0) + 1)));
        };
        const reinit = (base) => {
            for (const k of [...m.keys()]) if (k[0] === "!" && k.includes(":") && !/^![VA]:/.test(k) && k.slice(k.lastIndexOf(":") + 1) === tok(base)) m.delete(k);
        };
        const kill = (lhs) => {
            const plain = /^\w+$/.test(lhs);
            const indexed = (k) => (k.match(/\[(?:[^\[\]]|\[[^\[\]]*\])*\]/g) || []).some((i) => R("(?<![\\w.>])(?<!->)" + reEsc(lhs) + "(?!\\w)", "").test(i));
            for (const k of new Set([lhs, ...keys(), ...keys().map(tok)])) if (k === lhs || k.startsWith(lhs + "->") || k.startsWith(lhs + ".") || k.startsWith(lhs + "[") || plain && mentions(k, lhs) || !plain && indexed(k)) drop(k);
            for (const k of [...m.keys()]) if (k[0] === "f" && mentions(k.slice(1), (/\w+/.exec(lhs) || [lhs])[0])) m.delete(k);
        };
        const done = [], stored = new Map();
        const overwritten = (key, upto) => {
            if (!stored.has(key)) return false;
            let d = 0;
            for (const c of text.slice(stored.get(key), upto)) {
                if (c === "(" || c === "[" || c === "{") d++;
                else if (c === ")" || c === "]" || c === "}") d--;
                else if (!d && (c === "," || c === ";")) return false;
            }
            return true;
        };
        const ds = declText(text);
        if (ds) for (const d of ds) kill(d.name);
        for (const x of [...text.matchAll(R(EVENT.source, "g"))]) {
            const where = at + x.index;
            const g = x.slice(1);
            const n = helpers.length ? 2 : 1;
            const name = g[0] || (helpers.length ? g[1] : null);
            const [dup, lhs, op, pre, preName, amp, other] = g.slice(n);
            if (name) {
                const open = x.index + x[0].length;
                const args = splitTopArgs(text.slice(open, closeParen(text, open) - 1));
                const own = freers.has(name) || refs.at.has(name);
                const direct = REF_NAME.test(name) ? refClass(name) : "";
                if (!own && !direct && FREE1_NOT.test(name)) continue;
                const rels = own ? [] : [[direct || name === "JS_FreePropertyEnum" || FREE1_ARG2.test(name) ? 1 : 0, direct]];
                if (freers.has(name)) rels.push([freers.get(name), ""]);
                if (refs.at.has(name)) rels.push([refs.at.get(name), refs.cls.get(name)]);
                for (const [argAt, ref] of rels) {
                const cls = ref || (own || /^(?:free|cfree|g_free|js_free|js_free_rt)$/.test(name) ? "" : name + ":");
                const raw1 = args[argAt];
                if (raw1 === undefined) continue;
                if (!own && /_(?:free|destroy|Delete)$/.test(name) && name !== "g_free" && name !== "js_free" && args.length !== 1) continue;
                const key = unwrap(raw1).replace(/\s+/g, "");
                if (!/^\**[A-Za-z_]\w*(?:(?:->|\.)\w+|\[[^\[\]]*\])*$/.test(key) || /\+\+|--/.test(key)) continue;
                if (cls && !ref && !/(?:^|[;{}):]|\belse|\bdo)\s*$/.test(text.slice(Math.max(0, x.index - 40), x.index))) continue;
                if (ref && /^(?:JS_ATOM_\w+|[A-Z][A-Z0-9_]*)$/.test(key)) continue;
                if (overwritten(key, x.index)) continue;
                if (ref && (m.has("n" + key) || m.has("i" + key) || /^\s*[A-Z_][A-Z0-9_]*\s*\([^;{]*\{/.test(text) && text.slice(0, x.index).includes("{"))) continue;
                if ((cls || own) && looped.has(key)) continue;
                const t = tok(key);
                const held = ref ? +m.get("+" + t) || 0 : 0;
                if (held > 1) m.set("+" + t, String(held - 1));
                else if (held) m.delete("+" + t);
                else {
                    if (m.has("!" + cls + t) && !hits.has(where)) hits.set(where, { v: key, fn: name });
                    m.set("!" + cls + t, "1");
                }
                m.set("v" + key, t);
                done.push([x.index, closeParen(text, open)]);
                }
            } else if (dup) {
                const open = x.index + x[0].length;
                const to = splitTopArgs(text.slice(open, closeParen(text, open) - 1))[1];
                if (to) kill(to.replace(/\s+/g, ""));
            } else if (lhs) {
                const k = lhs.replace(/\s+/g, "");
                const rhs = op === "=" ? unwrap(rhsOf(text, x.index + x[0].length)).replace(/\s+/g, "") : "";
                const simple = /^[A-Za-z_]\w*(?:(?:->|\.)\w+)*$/.test(rhs) ? tok(rhs) : null;
                const before = text.slice(Math.max(0, x.index - 60), x.index);
                const decl = /^\*+\w+$/.test(k) && /[A-Za-z_]\w*\s*$/.test(before) && !/\b(?:return|else|do)\s*$/.test(before);
                const target = decl ? k.replace(/^\*+/, "") : k;
                kill(target);
                for (const k of [...m.keys()]) if ((k[0] === "n" || k[0] === "i") && (k.slice(1) === target || k.slice(1).startsWith(target + "->") || k.slice(1).startsWith(target + "."))) m.delete(k);
                if (op === "=") {
                    stored.set(target, x.index);
                    if (/^JS_(?:UNDEFINED|NULL|EXCEPTION|UNINITIALIZED|TRUE|FALSE)$/.test(rhs)) m.set("n" + target, "1");
                    else if (/^JS_New(?:Int32|Int64|Uint32|Float64|Bool)\(/.test(rhs) && closeParen(rhs, rhs.indexOf("(") + 1) === rhs.length) m.set("i" + target, "1");
                }
                const self = /^JS_Dup(?:Value|Atom)(?:RT)?\(\w+,(.*)\)$/.exec(rhs);
                if (self && self[1] === target) credit(target);
                if (op === "=" && seenCond.has(target) && local(target) && !taken(target) && /^(?:0|1|true|false|TRUE|FALSE|NULL)$/.test(rhs)) m.set("f" + target, FLAG_LIT[rhs] || rhs);
                if (target[0] === "*") kill(target.replace(/^\*+/, ""));
                const inner = /^(\w+)(?:->|\.|\[)/.exec(target);
                if (inner) reinit(inner[1]);
                if (simple !== null && simple !== target && freed.has(target) && (freed.has(rhs) || marks(simple).length)) m.set("v" + target, simple);
            } else if (pre) kill(preName);
            else if (amp) {
                if (!done.some(([a, b]) => x.index > a && x.index < b)) {
                    kill(amp);
                    for (const k of [...m.keys()]) if ((k[0] === "n" || k[0] === "i") && (/[A-Za-z_]\w*/.exec(k.slice(1)) || [""])[0] === amp) m.delete(k);
                }
            } else if (other) {
                const open = x.index + x[0].length;
                const args = splitTopArgs(text.slice(open, closeParen(text, open) - 1));
                if (REF_DUP.test(other)) {
                    if (args.length === 2 && /(?:^|[;{})]|\belse|\bdo)\s*$/.test(text.slice(Math.max(0, x.index - 40), x.index))) credit(unwrap(args[1]).replace(/\s+/g, ""));
                    continue;
                }
                const sets = FILE_ASSIGNS.get(other);
                for (const v of sets ? [...sets.names, ...sets.at.map((i) => unwrap(args[i] || "").replace(/\s+/g, "")).filter((a) => a)] : []) kill(v);
                for (const k of [...m.keys()]) if ((k[0] === "n" || k[0] === "i") && !/^JS_(?:Is|Free)/.test(other) && clobbered(k.slice(1), args)) m.delete(k);
                for (const a of args) {
                    const base = unwrap(a).replace(/\s+/g, "");
                    if (!/^[A-Za-z_]\w*(?:(?:->|\.)\w+)*$/.test(base)) continue;
                    reinit(base);
                    for (const k of keys()) if (k.startsWith(base + "->") || k.startsWith(base + ".") || k.startsWith(base + "[")) drop(k);
                }
            }
        }
        return m;
    };
    const freed = new Set();
    for (const c of body.matchAll(R((helpers.length ? FREE24.source + "|(?<![\\w.>])(?:" + helpers.join("|") + ")\\s*\\(" : FREE24.source), "g")))
        for (const a of splitTopArgs(body.slice(c.index + c[0].length, closeParen(body, c.index + c[0].length) - 1))) freed.add(unwrap(a).replace(/\s+/g, ""));
    const apply = (st, fn) => {
        const out = new Set();
        for (const s of st) {
            const next = fn(dec(s));
            if (next !== null) out.add(enc(next));
        }
        return capStates(out, dec, enc);
    };
    const assume = (text, st, truth) => {
        const c = text.trim();
        const tag = /^(!?)\s*(?:(?:un)?likely\s*\(\s*)?(!?)\s*JS_Is(Exception|Undefined|Null|Uninitialized|Bool)\s*\(\s*([A-Za-z_]\w*(?:(?:->|\.)\w+|\[[^\[\]]*\])*)\s*\)\s*\)?$/.exec(c);
        if (tag) {
            if (truth !== (tag[1] + tag[2] !== "!")) return st;
            const key = tag[4].replace(/\s+/g, ""), out = new Set();
            for (const s of st) {
                const e = dec(s);
                if (tag[3] === "Exception" && e.has("i" + key)) continue;
                e.set("n" + key, "1");
                out.add(enc(e));
            }
            return capStates(out, dec, enc);
        }
        const m = /^(!?)\s*([A-Za-z_]\w*(?:(?:->|\.)\w+)*)$/.exec(c);
        if (!m) return st;
        const val = (m[1] === "!") !== truth ? "1" : "0";
        if (st.size > STATE_CAP * 2) return st;
        const out = new Set();
        for (const s of st) {
            const e = dec(s);
            const had = e.get("f" + m[2]);
            if (had !== undefined && had !== val) continue;
            if (seenCond.get(m[2]) > 1) e.set("f" + m[2], val);
            out.add(enc(e));
        }
        return out;
    };
    pathWalk(body, {
        start: [""], loops: true, jumps: gotoTargets,
        stmt: (text, st, at) => apply(st, (e) => step(text, e, at)),
        cond: (text, st) => [assume(text, st, true), assume(text, st, false)],
        exit: () => {},
    });
    return hits;
}

check("D24-double-dispose", "warn", "free/close/fclose of the same resource twice with no reassignment", (path, raw, blank, fns, out) => {
    const freers = fileFreers(blank, fns);
    const refs = refFreers(blank, fns);
    FILE_ASSIGNS = macroAssigns(blank);
    for (const [name, sig, , , , , body, off] of fns) {
        const own = new Map(freers), at2 = new Map(refs.at);
        own.delete(name);
        at2.delete(name);
        for (const [at, h] of doubleFrees(body, sig, own, { at: at2, cls: refs.cls }))
            out.push(new Defect("D24", "warn", path, lineOf(blank, off + at), h.fn + "(" + h.v + ") again",
                h.fn + "(" + h.v + ") may release what an earlier release on the same path already released"));
    }
});

check("D25-free-of-stack", "error", "free()/close() of a local array or &local (stack memory)", (path, raw, blank, fns, out) => {
    for (const [, sig, , , , , body, off] of fns) {
        for (const [at, f] of ptrFlow(body, bodyRaw(raw, off, body), sig).frees) {
            const lit = f.root.startsWith("lit:");
            out.push(new Defect("D25", "error", path, lineOf(blank, off + at), f.fn + "(" + f.arg + ")",
                lit ? "free() of a string literal -- not heap memory" : f.fn + " of stack memory (" + f.root + ")"));
        }
        for (const m of raw.slice(off, off + body.length).matchAll(/\bfree\s*\(\s*(?:\(\s*\w[\w\s]*\*\s*\)\s*)?"/g)) {
            if (body[m.index] !== "f") continue;
            out.push(new Defect("D25", "error", path, lineOf(blank, off + m.index), "free(literal)",
                "free() of a string literal -- not heap memory"));
        }
        for (const m of body.matchAll(/(?<![\w.>])close\s*\(\s*&\s*(\w+)/g)) {
            out.push(new Defect("D25", "error", path, lineOf(blank, off + m.index), "close(&" + m[1] + ")",
                "close() of the ADDRESS of a local -- not a descriptor"));
        }
    }
});

check("D26-stack-addr-returned", "error", "return &local (dangling pointer)", (path, raw, blank, fns, out) => {
    for (const [, sig, , , , , body, off] of fns) {
        const decls = declsOf(body);
        for (const [at, r] of ptrFlow(body, bodyRaw(raw, off, body), sig).returns) {
            const d = decls.get(r.root);
            if (d && d.static) continue;
            out.push(new Defect("D26", "error", path, lineOf(blank, off + at), "return " + r.expr.slice(0, 60),
                "address of a local (" + r.root + ") outlives the frame"));
        }
    }
});

check("D27-stack-addr-stored", "warn", "address of a local stored into a pointer/global/struct field", (path, raw, blank, fns, out) => {
    for (const [, sig, , , , , body, off] of fns) {
        for (const [at, s] of ptrFlow(body, bodyRaw(raw, off, body), sig).stores) {
            emit(out, new Defect("D27", "warn", path, lineOf(blank, off + at),
                bodyRaw(raw, off + at, body.slice(at, at + 50)),
                "&" + s.root + " (a local) escapes into " + s.dst), { body, sig, at, end: s.end, dst: s.dst, v: s.root });
        }
    }
});

stage("D27", "static-storage", (c) => { const d = declsOf(c.body).get(c.v); return !!d && d.static; });
stage("D27", "param-rebind", (c) => /^\w+$/.test(c.dst) && fnParams(c.sig).has(c.dst));
stage("D27", "member-of-local", (c) => {
    const m = /^([A-Za-z_]\w*)(?:\[[^\]]*\])*\./.exec(c.dst);
    const d = m && declsOf(c.body).get(m[1]);
    return !!d && !d.static && !c.dst.includes("->") && !fnParams(c.sig).has(m[1]);
});
stage("D27", "restored-before-exit", (c) => {
    const tail = c.body.slice(c.end);
    const ret = tail.search(/\breturn\b/);
    const scope = ret < 0 ? tail : tail.slice(0, ret);
    const dst = c.dst.replace(/^\*/, "").split("->").map(reEsc).join("\\s*->\\s*");
    return R("(?<![\\w>.])" + (c.dst[0] === "*" ? "\\*\\s*" : "") + dst + "\\s*=(?!=)\\s*(?!&\\s*" + c.v + "\\b|" + c.v + "\\b)", "").test(scope);
});

function d28Guarded(rest, v, at) {
    const test = R("(?<![\\w.>])" + v + "\\s*(?:\\?|&&)|&&\\s*" + v + "\\b(?!\\s*(?:\\[|->|\\.))", "");
    const named = (x) => R("(?<![\\w.>])" + x + "\\b(?!\\s*(?:\\[|->|\\.|=(?!=)))", "");
    const start = (k) => Math.max(rest.lastIndexOf(";", k), rest.lastIndexOf("{", k), rest.lastIndexOf("}", k)) + 1;
    const stmt = rest.slice(start(at - 1), at);
    if (test.test(stmt)) return true;
    for (const m of rest.slice(0, at).matchAll(/\b(?:for|while|if)\s*\(/g)) {
        const end = closeParen(rest, m.index + m[0].length);
        const cond = rest.slice(m.index + m[0].length, end - 1);
        if (!test.test(cond) && !(/^if/.test(m[0]) && named(v).test(cond) && !/!/.test(cond))) continue;
        if (at < end + d30Loop(rest, end).length + 1) return true;
    }
    for (const m of rest.slice(0, at).matchAll(/(?<![\w.>])(\w+)\s*=(?!=)\s*([^;{}]*);/g)) {
        if (m[1] === v || !test.test(m[2])) continue;
        const flag = "(?<![\\w.>])" + m[1] + "\\b";
        if (R("\\bif\\s*\\([^;{]*" + flag, "").test(rest.slice(m.index + m[0].length, at)) || R(flag + "[^;{}?]*\\?", "").test(stmt)) return true;
    }
    return false;
}
check("D28-deref-before-nullcheck", "warn", "allocation result dereferenced before any NULL test", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(R("\\b(\\w+)\\s*=\\s*(?:\\(\\s*[\\w\\s]+\\*+\\s*\\)\\s*)?(?:" + D28_FNS + ")\\s*\\("))) {
            const v = m[1];
            const mEnd = m.index + m[0].length;
            const rest = body.slice(mEnd, mEnd + 300);
            const starred = /(?:^|[;{}()]|\belse\b)\s*\*+\s*$/.test(body.slice(Math.max(0, m.index - 40), m.index));
            const deref = d28First(rest, v, starred);
            if (!deref) continue;
            if (d28OldGuard(rest.slice(0, deref.index), v)) continue;
            const before = body.slice(Math.max(0, m.index - 80), m.index);
            const lp = /((?:[A-Za-z_]\w*(?:\s*\[[^\]]*\])*\s*(?:->|\.)\s*)+)$/.exec(before);
            emit(out, new Defect("D28", "warn", path, lineOf(blank, off + mEnd + deref.index), v + deref[0],
                v + " is dereferenced before any NULL check"), { v, rest, starred, body, mEnd, head: lp ? before.slice(0, lp.index) : before, lval: lp ? lp[1].replace(/\s+/g, "") + v : v });
        }
    }
});

stage("D28", "governed-by-guard", (c) => {
    const uses = [...blankSizeof(c.rest).matchAll(R(c.starred ? "\\b" + c.v + "\\s*(?:\\[|->|\\.)" : d28Use(c.v), "g"))].filter((u) => !d28Guarded(c.rest, c.v, u.index));
    if (!uses.length) return false;
    const atom = R("^(?:" + c.v + "|" + c.v + "\\s*!=\\s*(?:NULL|0)|NULL\\s*!=\\s*" + c.v + ")$", "");
    const guards = guardRegions(c.body).filter((r) => r.cat >= c.mEnd && r.atoms.some((x) => atom.test(x)));
    return uses.every((u) => guards.some((r) => c.mEnd + u.index >= r.from && c.mEnd + u.index < r.to));
});

export function blankSizeof(s) {
    let o = s;
    for (const m of s.matchAll(/\b(?:sizeof|_Alignof|alignof|__alignof__|offsetof)\b\s*(\()?/g)) {
        let e;
        if (m[1]) e = closeParen(s, m.index + m[0].length);
        else {
            const t = /^\**\s*\w+(?:\s*(?:\[[^\]]*\]|->\s*\w+|\.\s*\w+))*/.exec(s.slice(m.index + m[0].length));
            e = m.index + m[0].length + (t ? t[0].length : 0);
        }
        o = o.slice(0, m.index) + " ".repeat(e - m.index) + o.slice(e);
    }
    return o;
}
const D28_FNS = "js_mallocz?|malloc|calloc|realloc|reallocarray|aligned_alloc|strdup|strndup|js_strdup|js_strndup|fopen|fdopen|opendir|popen";
function d28Use(v) {
    return "\\b" + v + "\\s*(?:\\[|->|\\.)|\\b(?:memcpy|memset|memmove|strcpy|strncpy|strcat|snprintf|strlen|fgetc|fgets|fputs|fputc|fread|fwrite|fprintf|fscanf|fseek|ftell|fclose|pclose|readdir|closedir)\\s*\\([^;()]*(?<![\\w.>])" + v + "\\b(?!\\s*(?:->|\\.))|(?<=[;{}=(,]\\s*)\\*\\s*" + v + "\\b";
}
function d28First(rest, v, starred) {
    return [...blankSizeof(rest).matchAll(R(starred ? "\\b" + v + "\\s*(?:\\[|->|\\.)" : d28Use(v), "g"))].find((u) => !d28Guarded(rest, v, u.index));
}
function d28OldGuard(text, v) {
    const both = R("(?<![\\w.>])" + v + "\\s*&&|&&\\s*" + v + "\\b", "");
    const pre = text.replace(/\bif\s*\([^;{}]*\)/g, (c) => (both.test(c) ? " " : c));
    return R("\\bif\\s*\\([^)]*\\b" + v + "\\b", "").test(pre) || R("!\\s*" + v + "\\b", "").test(pre) || R("\\b" + v + "\\s*==", "").test(pre);
}
stage("D28", "sizeof-operand", (c) => {
    const d = d28First(c.rest, c.v, c.starred);
    return !d || d28OldGuard(c.rest.slice(0, d.index), c.v);
});
stage("D28", "assign-in-condition", (c) => /\(\s*$/.test(c.head));
stage("D28", "member-lvalue", (c) => {
    if (c.lval === c.v) return false;
    const p = c.lval.split(/(->|\.|\[|\])/).filter(Boolean).map((t) => (/^\w+$/.test(t) ? t : reEsc(t))).join("\\s*");
    const d = R("(?<![\\w>.])" + p + "\\s*(?:\\[|->|\\.)", "").exec(blankSizeof(c.rest));
    if (!d) return true;
    const pre = c.rest.slice(0, d.index);
    return R("!\\s*\\(?\\s*" + p + "\\b", "").test(pre) || R("\\b" + p + "\\s*[!=]=", "").test(pre) || R("\\bif\\s*\\([^;{]*\\b" + p + "\\b", "").test(pre);
});
stage("D28", "balanced-nullcheck", (c) => {
    const d = d28First(c.rest, c.v, c.starred);
    if (!d) return true;
    const pre = blankSizeof(c.rest.slice(0, d.index));
    if (R("\\bNULL\\s*[!=]=\\s*" + c.v + "\\b|\\b" + c.v + "\\s*!=", "").test(pre)) return true;
    for (const m of pre.matchAll(/\b(?:if|while)\s*\(/g)) {
        const cond = pre.slice(m.index + m[0].length, closeParen(pre, m.index + m[0].length));
        if (R("(?<![\\w.>])" + c.v + "\\s*&&|&&\\s*" + c.v + "\\b", "").test(cond)) continue;
        if (R("\\b" + c.v + "\\b(?!\\s*(?:\\[|->|\\.))", "").test(cond)) return true;
    }
    return false;
});

const RES_ACQ = "malloc|calloc|realloc|reallocarray|aligned_alloc|js_malloc|js_mallocz|js_malloc_rt|js_mallocz_rt|js_strdup|js_strndup|strdup|strndup|realpath|socket|accept4?|fopen|fdopen|freopen|tmpfile|popen|opendir|fdopendir|open|openat|creat|mkstemp|mkostemp|memfd_create|shm_open|timerfd_create|signalfd|inotify_init1?|mmap|dup|fcntl|epoll_create1?|kqueue|eventfd";
const RESOURCE_LEAK = new RegExp("(?<![\\w.>\\]])\\b(\\w+)\\s*=\\s*(?:\\(\\s*[\\w\\s]+\\*+\\s*\\)\\s*)?(" + RES_ACQ + ")\\s*\\(|(?<![\\w.>])(posix_memalign|asprintf|vasprintf)\\s*\\(\\s*(?:\\([^()]*\\)\\s*)?&\\s*(\\w+)\\s*,", "g");
const RELEASE = { fopen: "fclose", fdopen: "fclose", freopen: "fclose", tmpfile: "fclose", popen: "pclose", opendir: "closedir", fdopendir: "closedir", mmap: "munmap",
    js_malloc: "js_free", js_mallocz: "js_free", js_strdup: "js_free|JS_FreeCString", js_strndup: "js_free", js_malloc_rt: "js_free_rt", js_mallocz_rt: "js_free_rt" };
for (const f of ["malloc", "calloc", "realloc", "reallocarray", "aligned_alloc", "strdup", "strndup", "realpath", "posix_memalign", "asprintf", "vasprintf"]) RELEASE[f] = "free";
for (const f of RES_ACQ.split("|")) { const k = f.replace(/[?4]|1\?$/g, ""); if (!RELEASE[k]) RELEASE[k] = "close"; }
for (const f of ["accept4", "inotify_init", "inotify_init1", "epoll_create", "epoll_create1"]) RELEASE[f] = "close";
const BORROWERS = /^(?:strlen|strcmp|strncmp|strcasecmp|memcmp|atoi|atol|strtol|strtoul|strtod|fread|fwrite|fgets|fputs|read|write|send|recv|feof|ferror|fileno|printf|fprintf|snprintf|if|while|sizeof|return|switch)$/;
function flowsValue(e, v, depth = 0) {
    if (depth > 12) return true;
    e = unwrap(e);
    const t = ternaryAt(e);
    if (t) return flowsValue(t[1].trim() ? t[1] : t[0], v, depth + 1) || flowsValue(t[2], v, depth + 1);
    const commas = topParts(e, ",");
    if (commas.length > 1) return flowsValue(commas[commas.length - 1][0], v, depth + 1);
    const braced = /^(?:\([^()]*\)\s*)?\{([\s\S]*)\}$/.exec(e);
    if (braced) return topParts(braced[1], ",").some(([p]) => flowsValue(p.replace(/^\s*(?:\.\s*\w+|\[[^\]]*\])+\s*=(?!=)/, ""), v, depth + 1));
    const call = /^([A-Za-z_]\w*)\s*\(/.exec(e);
    if (call && closeParen(e, call[0].length) === e.length)
        return !BORROWERS.test(call[1]) && topParts(e.slice(call[0].length, -1), ",").some(([p]) => flowsValue(p, v, depth + 1));
    const terms = sumTerms(e);
    return terms.some((x) => unwrap(x) === v || terms.length === 1 && x === "&" + v);
}
function resourceKept(body, v, rel, freers, depth = 0) {
    const decls = declsOf(body);
    const d = decls.get(v);
    if (d && d.static || d29Attached(body, v)) return true;
    for (const m of body.matchAll(R("(?<![\\w.>])(" + rel + (freers.size ? "|" + [...freers.keys()].join("|") : "") + "|fdopen|fdopendir)\\s*\\(", "g"))) {
        const open = m.index + m[0].length;
        if (topParts(body.slice(open, closeParen(body, open) - 1), ",").some(([a]) => unwrap(a) === v)) return true;
    }
    for (const m of body.matchAll(/\breturn\b([^;]*);/g)) if (flowsValue(m[1], v)) return true;
    for (const [text, , kind] of leaves(body)) {
        if (!R("(?<![\\w.>])" + v + "\\b", "").test(text)) continue;
        const ds = kind === "cond" ? null : declText(text);
        if (ds) {
            for (const x of ds) if (x.init !== null && x.name !== v && (x.init[0] === "{" || /^\([^()]*\)\s*\{/.test(x.init) || x.ptr || !x.dims) && flowsAlias(x.init, v)
                && (x.static || x.init[0] === "{" || x.init[0] === "(" || depth < 2 && resourceKept(body, x.name, rel, freers, depth + 1))) return true;
            continue;
        }
        for (const m of text.matchAll(PTR_ASSIGN)) {
            const lhs = m[1].replace(/\s+/g, "");
            const rhs = rhsOf(text, m.index + m[0].length);
            if (lhs === v || !flowsAlias(rhs, v)) continue;
            if (!/^\w+$/.test(lhs) || /\*\s*$/.test(text.slice(0, m.index)) || !decls.has(lhs) || decls.get(lhs).static) return true;
            if (depth < 2 && resourceKept(body, lhs, rel, freers, depth + 1)) return true;
        }
        if (/\{/.test(text) && R("\\([\\w\\s*]+(?:\\[[^\\]]*\\])?\\)\\s*\\{[^{}]*(?<![\\w.>])" + v + "\\s*[,}]", "").test(text)) return true;
    }
    return false;
}
function d29Attached(body, v) {
    for (const m of body.matchAll(/(?<![\w.>])(JS_SetOpaque|list_add|list_add_tail|dyn_res_wrap)\s*\(/g)) {
        const open = m.index + m[0].length;
        const args = topParts(body.slice(open, closeParen(body, open) - 1), ",").map(([a]) => unwrap(a));
        if (m[1] === "dyn_res_wrap" ? args[3] === v && args.length === 5 && !/^(?:NULL|0|nullptr)$/.test(args[4]) :
            m[1] === "JS_SetOpaque" ? args[1] === v : R("^&\\s*\\(?\\s*" + v + "\\s*\\)?\\s*->\\s*[\\w.]+$", "").test(args[0] || "")) return true;
    }
    return false;
}
function d29OutParam(body, params, v, at) {
    return params.has(v) && /(?:[;{}):]|\belse\b)\s*\*+\s*$/.test(body.slice(Math.max(0, at - 80), at)) &&
        !R("(?:(?<![\\w.>*\\s])|(?<=[;{}()])\\s*|(?<=\\n)[ \\t]*)" + v + "\\s*=(?!=)", "").test(body);
}
function d29Freers(blank, fns) {
    const out = fileFreers(blank, fns);
    for (const [name, sig, , , , , body] of fns) {
        const params = [...fnParams(sig)].map((q) => (/^\w+$/.test(q) ? q : ""));
        const top = parseStmts(body).list[0];
        if (FREE1_NOT.test(name)) continue;
        for (const x of (top && top.list) || []) {
            const xt = body.slice(x.at, x.end || body.indexOf(";", x.at) + 1);
            if (/\breturn\b/.test(xt) && !NULL_GUARD_RET.test(xt)) break;
            if (NULL_GUARD_RET.test(xt)) continue;
            const m = x.k === "" && /^\s*js_free(?:_rt)?\s*\(\s*\w+\s*,\s*([A-Za-z_]\w*)\s*\)\s*;/.exec(x.text);
            if (m && params.includes(m[1]) && !R("\\b" + m[1] + "\\s*=(?!=)", "").test(body)) out.set(name, params.indexOf(m[1]));
        }
    }
    return out;
}
function flowsAlias(e, v) {
    e = unwrap(e);
    if (/^[A-Za-z_]\w*\s*\(/.test(e)) return false;
    return flowsValue(e, v);
}
check("D29-resource-no-dispose", "info", "acquired resource never released/returned in its function (leak smell; cleanup labels make this noisy -- review only)", (path, raw, blank, fns, out) => {
    const freers = d29Freers(blank, fns);
    for (const [name, sig, , , , , body, off] of fns) {
        const own = new Map(freers);
        own.delete(name);
        const params = fnParams(sig);
        for (const m of body.matchAll(RESOURCE_LEAK)) {
            const v = m[1] || m[4], fn = m[2] || m[3];
            const args = splitTopArgs(body.slice(m.index + m[0].length, closeParen(body, m.index + m[0].length) - 1));
            if (fn === "realpath" && !/^(?:NULL|0)$/.test(args[1] || "")) continue;
            if (fn === "fcntl" && !/\bF_DUPFD/.test(args[1] || "")) continue;
            if (fn === "fdopen" && !declsOf(body).has(v)) continue;
            if (fn === "mmap" && params.has((/^[A-Za-z_]\w*/.exec(unwrap(args[0] || "")) || [""])[0]) && /\bMAP_FIXED\b/.test(args[3] || "")) continue;
            if (d29OutParam(body, params, v, m.index)) continue;
            const rel = RELEASE[fn];
            if (resourceKept(body, v, rel, own)) continue;
            out.push(new Defect("D29", "info", path, lineOf(blank, off + m.index), v + " = " + fn + "(...)",
                "no " + rel.split("|")[0] + "(" + v + ") and no ownership transfer visible in " + name));
        }
        for (const m of body.matchAll(R("(?<![\\w.>\\]])([A-Za-z_]\\w*)\\s*\\.\\s*(\\w+)\\s*=\\s*(?:\\(\\s*[\\w\\s]+\\*+\\s*\\)\\s*)?(malloc|calloc|strdup|strndup|js_malloc|js_mallocz|js_strdup|fopen|opendir)\\s*\\("))) {
            const [, base, field, fn] = m;
            const d = declsOf(body).get(base);
            if (!d || d.ptr || d.dims || d.static || R("(?<![\\w.>])" + base + "\\b(?!\\s*(?:\\.|\\[))", "g").exec(body.replace(R("\\b" + d.type + "\\s+" + base + "\\b"), ""))) continue;
            if (R("(?<![\\w.>])(?:free|fclose|closedir|js_free|JS_FreeCString)\\s*\\([^;]*?(?<![\\w.>])" + base + "\\s*\\.\\s*" + field + "\\b|=\\s*" + base + "\\s*\\.\\s*" + field + "\\b|\\breturn\\s+" + base + "\\s*\\.", "").test(body)) continue;
            out.push(new Defect("D29", "info", path, lineOf(blank, off + m.index), base + "." + field + " = " + fn + "(...)",
                "no release of " + base + "." + field + " and the local " + base + " never leaves " + name));
        }
    }
});

function d30Loop(body, j) {
    let i = j;
    while (i < body.length && /\s/.test(body[i])) i++;
    if (body[i] !== "{") {
        const e = body.indexOf(";", i);
        return body.slice(i, e < 0 ? body.length : e + 1);
    }
    let d = 0;
    for (let k = i; k < body.length; k++) {
        if (body[k] === "{") d++;
        else if (body[k] === "}" && --d === 0) return body.slice(i, k + 1);
    }
    return body.slice(i);
}
function d30Indexed(c) {
    return [...c.loop.matchAll(R("(\\w+)\\s*(?:\\([^()]*\\)\\s*)?\\[[^\\]]*\\b" + c.v + "\\b[^\\]]*\\]", "g"))].map((m) => m[1]);
}
const D30_INCL = /(?:mask|max|last|^hi|^top|^om)$|^(?:DYN_)?MAX|_FLOAT64$/i;
const D30_LEN = /^(?:n|len|length|count|size|cnt|num\w*|\w+_(?:len|count|size|n)|(?:countof|ARRAY_SIZE|lengthof|LEN|N_ELEMS)\s*\(.*|sizeof\b.*)$/;
const D30_BOUND = "(sizeof\\s*\\(?\\s*\\w+\\s*\\)?\\s*\\/\\s*sizeof\\s*(?:\\([^()]*(?:\\[[^\\]]*\\])?\\)|\\*?\\s*\\w+(?:\\[0\\])?)|(?:countof|ARRAY_SIZE|lengthof|LEN|N_ELEMS)\\s*\\(\\s*[\\w.>-]+\\s*\\)|[A-Za-z_]\\w*(?:\\s*(?:->|\\.)\\s*\\w+)*|\\d+)";
const D30_ASC = [
    new RegExp("^\\s*\\(?\\s*(?:\\+\\+|--)?\\s*(?<v>[A-Za-z_]\\w*)\\s*(?:\\+\\+)?\\s*<=\\s*(?<b>" + D30_BOUND.slice(1) + "(?<tail>[\\s\\S]*)$"),
    new RegExp("^\\s*(?<b>" + D30_BOUND.slice(1) + "\\s*>=\\s*(?:\\+\\+)?\\s*(?<v>[A-Za-z_]\\w*)\\s*(?:\\+\\+)?(?<tail>)\\s*$"),
    new RegExp("^\\s*(?:\\+\\+)?\\s*(?<v>[A-Za-z_]\\w*)\\s*(?:\\+\\+)?\\s*<\\s*\\(?\\s*(?<b>" + D30_BOUND.slice(1) + "\\s*\\+\\s*1\\s*\\)?(?<tail>)\\s*$"),
    new RegExp("^\\s*\\(?\\s*(?<b>" + D30_BOUND.slice(1) + "\\s*\\+\\s*1\\s*\\)?\\s*>\\s*(?<v>[A-Za-z_]\\w*)(?<tail>)\\s*$"),
];
const D30_DESC = /^\s*(?:([A-Za-z_]\w*)\s*(?:>=\s*0|>\s*-\s*1)[uUlL]*|(?:0\s*<=|-\s*1\s*<)\s*([A-Za-z_]\w*))\s*$/;
function d30Loops(body) {
    const out = [];
    for (const m of body.matchAll(/\b(for|while)\s*\(/g)) {
        const open = m.index + m[0].length, close = closeParen(body, open);
        const head = body.slice(open, close - 1);
        const doWhile = m[1] === "while" && /\}\s*$/.test(body.slice(0, m.index)) && /^\s*;/.test(body.slice(close, close + 8));
        let loop, from = m.index;
        if (doWhile) {
            let d = 0, k = body.lastIndexOf("}", m.index);
            for (; k >= 0; k--) {
                if (body[k] === "}") d++;
                else if (body[k] === "{" && --d === 0) break;
            }
            if (k >= 0 && /\bdo\s*$/.test(body.slice(0, k))) { loop = body.slice(k, close); from = k; }
        }
        if (loop === undefined) loop = d30Loop(body, close);
        if (m[1] === "for") {
            const parts = topParts(head, ";");
            if (parts.length === 3) out.push({ at: from, shown: m.index, init: parts[0][0], cond: parts[1][0], loop: loop + " " + parts[2][0], isFor: true });
        } else out.push({ at: from, shown: m.index, init: "", cond: head, loop: head + " " + loop, isFor: false });
    }
    for (const m of body.matchAll(/\bif\s*\(/g)) {
        const open = m.index + m[0].length, close = closeParen(body, open);
        const g = /^\s*\{?\s*goto\s+(\w+)\s*;/.exec(body.slice(close, close + 80));
        if (!g) continue;
        const label = R("(?<![\\w?])" + g[1] + "\\s*:(?!:)", "").exec(body);
        if (label && label.index < m.index) out.push({ at: label.index, shown: m.index, init: "", cond: body.slice(open, close - 1), loop: body.slice(label.index, close), isFor: false });
    }
    return out;
}
check("D30-loop-le-index", "warn", "for (i = 0; i <= bound; ...) with i used as an index (off-by-one; the '<' form is the norm)", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const lp of d30Loops(body)) {
            const head = body.slice(0, lp.at);
            for (const atom of lp.cond.split(/&&/)) {
                let v, bound, tail = "", desc = false;
                const dm = D30_DESC.exec(atom);
                if (dm) {
                    v = dm[1] || dm[2];
                    const init = R("(?<![\\w.>])" + v + "\\s*=(?!=)\\s*([A-Za-z_][\\w.]*(?:->\\w+)*)\\s*(?=[,;]|$)", "g");
                    const as = lp.isFor && lp.init.trim() ? [...lp.init.matchAll(init)] : [...head.matchAll(init)];
                    if (!as.length) continue;
                    bound = as[as.length - 1][1];
                    desc = true;
                } else {
                    let hit = null;
                    for (const re of D30_ASC) if ((hit = re.exec(atom))) break;
                    if (!hit) continue;
                    ({ v, b: bound, tail } = hit.groups);
                    if (/^\s*\(/.test(tail)) continue;
                }
                if (v === bound) continue;
                const idx = R("\\[\\s*(?:\\+\\+|--)?\\s*" + v + "\\s*(?:\\+\\+|--)?\\s*\\]|\\*\\s*\\(\\s*[\\w.>-]+\\s*\\+\\s*" + v + "\\s*\\)", "");
                const atBound = R("\\[\\s*" + reEscape(bound) + "\\s*\\]", "");
                if (!idx.test(lp.loop) && !(lp.isFor && !desc && atBound.test(lp.loop))) continue;
                const short = bound.replace(/\s+/g, "").replace(/^.*(?:->|\.)/, "");
                if (desc) {
                    if (!D30_LEN.test(short)) continue;
                } else {
                    const own = lp.isFor && R("(?<![\\w.>])" + v + "\\s*=\\s*0[uUlL]*\\s*(?=,|$)", "").test(lp.init);
                    if (!own) {
                        if (lp.isFor && lp.init.trim()) continue;
                        if (!R("(?<![\\w.>])" + v + "\\s*=\\s*0[uUlL]*\\s*[,;]", "").test(head) || !D30_LEN.test(short)) continue;
                    }
                }
                emit(out, new Defect("D30", "warn", path, lineOf(blank, off + lp.shown),
                    bodyRaw(raw, off + lp.shown, body.slice(lp.shown, lp.shown + 50)),
                    desc ? "the first index equals the bound " + bound + " -- one past the end" : "'<=' over a length-like bound with " + v + " as index -- one past the end"),
                    { v, bound: bound.replace(/\s+/g, ""), loop: lp.loop, head, tail });
            }
        }
    }
});

stage("D30", "divided-bound", (c) => {
    if (!/^\s*(?:\/\s*[2-9]|>>\s*[1-9])/.test(c.tail)) return false;
    const ix = d30Indexed(c);
    return ix.length > 0 && ix.every((a) => R("\\b" + a + "\\s*\\[\\s*" + reEscape(c.bound) + "\\b", "").test(c.head + FILE_TEXT));
});
stage("D30", "inclusive-bound", (c) => D30_INCL.test(c.bound.replace(/^.*(?:->|\.)/, "")));
stage("D30", "sentinel-test", (c) => {
    const v = c.v, b = reEscape(c.bound);
    return R("\\b" + v + "\\s*(?:==|>=|<|!=)\\s*" + b + "(?![\\w.>-])|(?<![\\w.>-])" + b + "\\s*(?:==|<=|>|!=)\\s*" + v + "\\b", "").test(c.loop);
});
stage("D30", "window-difference", (c) => /^\s*-\s*[\w(]/.test(c.tail));
stage("D30", "child-array", (c) => {
    const ix = d30Indexed(c);
    return ix.length > 0 && ix.every((a) => /^(?:\w*_)?(?:kid|kids|child|children|cnt)$/.test(a)) && /->n$/.test(c.bound);
});
stage("D30", "literal-in-decl", (c) => {
    if (!/^\d+$/.test(c.bound)) return false;
    const ix = d30Indexed(c);
    return ix.length > 0 && ix.every((a) => {
        const d = R("\\b" + a + "\\s*\\[\\s*(\\d+)\\s*\\]", "").exec(c.head);
        return !!d && +d[1] > +c.bound;
    });
});
stage("D30", "sized-plus-one", (c) => R("(?<![\\w.>-])" + reEscape(c.bound) + "\\s*\\+\\s*1\\b", "").test(c.head));

const D31_CAST = /\((?:const)?(?:unsigned|signed)?(?:size_t|ptrdiff_t|u?int(?:8|16|32|64)?_t|char|int|long|void)\**\)/g;
function d31Norm(a) {
    return a.replace(/\s+/g, "").replace(D31_CAST, "");
}
function d31Split(a) {
    let d = 0;
    for (let i = 0; i < a.length; i++) {
        const ch = a[i];
        if (ch === "(" || ch === "[") d++;
        else if (ch === ")" || ch === "]") d--;
        else if (d === 0 && i > 0 && (ch === "+" || (ch === "-" && a[i + 1] !== ">"))) return [a.slice(0, i), a.slice(i)];
    }
    return [a, ""];
}
function d31Chain(base) {
    const m = /^&?(\w+)/.exec(base);
    if (!m) return [];
    const t = [m[1]];
    let i = m[0].length;
    while (i < base.length) {
        const r = base.slice(i);
        const mm = /^(?:->|\.)(\w+)/.exec(r);
        if (mm) {
            t.push("." + mm[1]);
            i += mm[0].length;
            continue;
        }
        if (r[0] !== "[" && r[0] !== "(") break;
        const close = r[0] === "[" ? "]" : ")";
        let d = 0, j = 0;
        for (; j < r.length; j++) {
            if (r[j] === r[0]) d++;
            else if (r[j] === close && --d === 0) break;
        }
        t.push(r.slice(0, j + 1));
        i += j + 1;
    }
    return t;
}
function d31Diverge(c) {
    const x = d31Chain(c.dstBase), y = d31Chain(c.srcBase);
    for (let i = 0; i < Math.min(x.length, y.length); i++) if (x[i] !== y[i]) return [x[i], y[i], i];
    return null;
}
function d31ConstStep(p, q) {
    const ip = /^\[(.+)\]$/.exec(p), iq = /^\[(.+)\]$/.exec(q);
    if (!ip || !iq) return false;
    const re = (u, v) => R("^" + reEscape(u) + "[-+]\\d+$", "").test(v);
    return re(ip[1], iq[1]) || re(iq[1], ip[1]);
}
function reEscape(t) {
    return t.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}
function d31Span(off, n, other) {
    if (other !== "") return false;
    if (off === "+" + n) return true;
    const cl = /^\((\w+)<[^?]*\?\1:[^)]*\)\*(\w+)$/.exec(n);
    return !!cl && off === "+" + cl[1] + "*" + cl[2];
}

const D31_PTRCAST = /\((?:const|volatile|unsigned|signed|struct|union)*[A-Za-z_]\w*\*+(?:const|restrict)?\)/g;
function d31Arg(a) {
    let t = d31Norm(a).replace(D31_PTRCAST, "");
    while (t[0] === "(" && closeParen(t, 1) === t.length) t = t.slice(1, -1);
    return t;
}
function d31Alias(body, a) {
    const m = /^\w+/.exec(a);
    const d = m && declsOf(body).get(m[0]);
    if (!d || !d.ptr || d.dims || !d.init || [...body.matchAll(R("(?<![\\w.>])" + m[0] + "\\s*=(?!=)", "g"))].length !== 1) return a;
    const e = d31Arg(d.init);
    if (/^(?:NULL|0)\b/.test(e) || !/^&?[A-Za-z_]\w*(?:(?:->|\.)\w+)*(?:\[[^\[\]]*\])?(?:\+[\w.>-]+)?$/.test(e)) return a;
    return e + a.slice(m[0].length);
}
check("D31-memcpy-self-overlap", "warn", "memcpy between two expressions of the same buffer (needs memmove)", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(/(?<![\w.>])(?:__builtin_)?(memcpy|mempcpy|wmemcpy|memccpy|strcpy|wcscpy|stpcpy|strncpy|stpncpy|strcat|wcscat|strncat|v?snprintf|v?sprintf)\s*\(/g)) {
            const mEnd = m.index + m[0].length;
            const j = closeParen(body, mEnd);
            const args = splitTopArgs(body.slice(mEnd, j - 1));
            const printf = /printf$/.test(m[1]);
            if (args.length < (printf ? 3 : /^(?:str|wcs|stp)(?!n|pn)/.test(m[1]) ? 2 : 3)) continue;
            let dst = d31Arg(args[0]);
            const srcs = printf ? args.slice(/snprintf$/.test(m[1]) ? 3 : 2).map(d31Arg) : [d31Arg(args[1])];
            for (let src of srcs) {
                const root = (x) => (/^[&*(]*([A-Za-z_]\w*)/.exec(x) || [])[1];
                if (root(dst) !== root(src)) { dst = d31Alias(body, dst); src = d31Alias(body, src); }
                if (!root(dst) || root(dst) !== root(src)) continue;
                const [dstBase, dstOff] = d31Split(dst);
                const [srcBase, srcOff] = d31Split(src);
                if (printf && (src !== dstBase && src !== dst && !(srcBase === dstBase && srcOff))) continue;
                emit(out, new Defect("D31", "warn", path, lineOf(blank, off + m.index),
                    bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 60)),
                    m[1] + " with both operands rooted at '" + root(dst) + "': overlapping copy must be memmove"),
                    { dstBase, dstOff, srcBase, srcOff, n: printf ? "" : d31Norm(args[2] || ""), head: body.slice(Math.max(0, m.index - 400), m.index), amp: /^\s*&.*\]\s*$/.test(args[0]) && /^\s*&.*\]\s*$/.test(args[1]) });
                break;
            }
        }
    }
});
stage("D31", "distinct-field", (c) => {
    if (c.amp && /^\d+$/.test(c.n) && Number(c.n) > 4) return false;
    const d = d31Diverge(c);
    return !!d && ((d[0][0] === "." && d[1][0] === ".") || d31ConstStep(d[0], d[1]));
});
stage("D31", "distinct-call", (c) => {
    const d = d31Diverge(c);
    return !!d && d[2] > 0 && d[0][0] === "(" && d[1][0] === "(";
});
stage("D31", "disjoint-span", (c) => {
    if (c.dstBase !== c.srcBase) return false;
    if (d31Span(c.dstOff, c.n, c.srcOff) || d31Span(c.srcOff, c.n, c.dstOff)) return true;
    if (c.dstOff && c.srcOff && c.dstOff.slice(1) + c.srcOff.replace(/^\+/, "-") === c.n) return true;
    const st = /^\+(\w+)\*(.+)$/.exec(c.dstOff);
    return !!st && st[2] === c.n && (c.srcOff === "+(" + st[1] + "-1)*" + c.n || c.srcOff === "+(" + st[1] + "+1)*" + c.n);
});
stage("D31", "overlap-guard", (c) => {
    if (c.dstBase !== c.srcBase) return false;
    const h = c.head.replace(/\s+/g, "");
    const ids = (t) => new Set(t.match(/\b[A-Za-z_]\w*\b/g) || []);
    const a = ids(c.dstOff), b = ids(c.srcOff);
    const da = [...a].filter((v) => !b.has(v)), db = [...b].filter((v) => !a.has(v));
    if (da.length === 1 && db.length === 1 && R("if\\((?:" + da[0] + "==" + db[0] + "|" + db[0] + "==" + da[0] + ")\\)(?:return|continue|break|goto)\\b", "").test(h)) return true;
    const [lo, hi] = c.srcOff.startsWith(c.dstOff) ? [c.dstOff, c.srcOff] : [c.srcOff, c.dstOff];
    if (!hi.startsWith(lo) || !/^[-+]\w+$/.test(hi.slice(lo.length))) return false;
    const dist = hi.slice(lo.length + 1);
    return R("if\\((?:" + dist + ">=" + reEscape(c.n) + "|" + reEscape(c.n) + "<=" + dist + ")\\)\\{?$", "").test(h);
});

check("D32-strlen-in-loop-cond", "warn", "strlen() in a loop condition: O(n^2) rescans", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(/\b(?:for|while)\s*\(/g)) {
            const j = closeParen(body, m.index + m[0].length);
            const seg = body.slice(m.index, j);
            if (/\bstrlen\s*\(/.test(seg)) {
                out.push(new Defect("D32", "warn", path, lineOf(blank, off + m.index),
                    bodyRaw(raw, off + m.index, seg.slice(0, 70)),
                    "strlen re-evaluated every iteration -- hoist it"));
            }
        }
    }
});

const IO_WARN = /\b(recv|recvfrom|send|sendto|read|write|fread|fwrite|fgets)\s*\(/g;
const IO_INFO = /\b(connect|bind|listen|setsockopt|pthread_create)\s*\(/g;
const D33_BEST_EFFORT = /^setsockopt\s*\([^;]*?,\s*(?:SO_REUSEADDR|SO_REUSEPORT|SO_RCVBUF|SO_SNDBUF|TCP_NODELAY)\s*,/;
function d33Consumed(body, at) {
    const stmt = body.slice(Math.max(body.lastIndexOf(";", at), body.lastIndexOf("{", at), body.lastIndexOf("}", at)) + 1, at);
    if (/\breturn\b/.test(stmt)) return true;
    if (D33_BEST_EFFORT.test(body.slice(at, at + 200))) return true;
    return /\(\s*void\s*\)\s*$/.test(stmt) && /^fwrite\b/.test(body.slice(at, at + 8));
}
check("D33-partial-io-ignored", "warn", "IO call as a bare statement: partial read/write/recv goes undetected", (path, raw, blank, fns, out) => {
    const sev = TESTS_DIR.test(relp(path)) ? "info" : "warn";
    for (const [, , , , , , body, off] of fns) {
        for (const m of bareStatement(body, IO_WARN).filter((x) => !d33Consumed(body, x.index))) {
            out.push(new Defect("D33", sev, path, lineOf(blank, off + m.index),
                bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 50)),
                "return value dropped: short reads/writes and EOF are silent"));
        }
        for (const m of bareStatement(body, IO_INFO).filter((x) => !d33Consumed(body, x.index))) {
            out.push(new Defect("D33", "info", path, lineOf(blank, off + m.index),
                bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 50)),
                "failure of this call is ignored (bare statement)"));
        }
    }
});

check("D35-port-no-htons", "warn", "sin_port assigned without htons/htobe16 (endianness trap)", (path, raw, blank, fns, out) => {
    if (TESTS_DIR.test(relp(path))) return;
    for (const m of blank.matchAll(/\bsin6?_port\s*=(?!=)\s*([^;]{1,60});/g)) {
        const rhs = m[1];
        if (rhs.includes("htons") || rhs.includes("htobe") || rhs.includes("constant")) continue;
        const v = pyStrip(rhs).replace(/^(?:\(\s*[A-Za-z_][\w\s]*\)\s*)+/, "").trim();
        const raw1 = /^(?:0x[0-9a-fA-F]+|\d+)$/.test(v) && Number(v) !== 0;
        const raw2 = /^[A-Za-z_]\w*$/.test(v) && !/(?:^|_)(?:be|n|net)(?:_|$)|[Nn]et/.test(v) && !R("\\b" + v + "\\s*=\\s*(?:htons|htobe16|\\w+(?:->|\\.)sin6?_port\\b)", "").test(blank);
        if (raw1 || raw2) {
            out.push(new Defect("D35", "warn", path, lineOf(blank, m.index), "sin_port = " + pyStrip(rhs),
                "no htons(): network byte order required (a literal 0 is the only safe unconverted value)"));
        }
    }
});

check("D37-signal-handler-unsafe", "warn", "signal handler calling non-async-signal-safe functions", (path, raw, blank, fns, out) => {
    const unsafe = /\b(malloc|calloc|realloc|strdup|free|exit|printf|fprintf|snprintf|puts|fputs|syslog|fopen|fclose|fflush|pthread_mutex_\w+)\s*\(/g;
    const handlers = new Set();
    for (const m of blank.matchAll(/\bsignal\s*\(\s*\w+\s*,\s*&?\s*([a-z_]\w*)\s*\)|\bsa_(?:handler|sigaction)\s*=\s*&?\s*([a-z_]\w*)/g)) handlers.add(m[1] || m[2]);
    for (const [name, , , , , , body, off] of fns) {
        if (!(name.includes("sig") && name.includes("handler")) && !handlers.has(name)) continue;
        for (const m of body.matchAll(unsafe)) {
            out.push(new Defect("D37", "warn", path, lineOf(blank, off + m.index), m[1] + "() inside " + name,
                "not async-signal-safe (man 7 signal-safety)"));
        }
    }
});

const SIMD_CAST = /\(\s*(?:const\s+)?(__m128[a-z]*|__m256[a-z]*|__m512[a-z]*|u?int(?:8x16|16x8|32x4|64x2)_t|float(?:32x4|64x2)_t)\s*(?:const\s*)?\*\s*\)/g;
check("D38-simd-cast-align", "warn", "SIMD pointer cast + deref: alignment UB unless loadu/storeu/memcpy", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(SIMD_CAST)) {
            const mEnd = m.index + m[0].length;
            const tail = body.slice(mEnd, mEnd + 60);
            if (/^\s*\w+\s*=/.test(tail)) continue;
            const window = body.slice(Math.max(0, m.index - 48), mEnd + 48);
            if (/_mm\d*_\w*(loadu|storeu)\w*|vld1q|memcpy|\bloadu\b|\bstoreu\b/.test(window)) continue;
            if (/^\s*(?:\*\s*\w+|\()/.test(tail) || /^\s*\w+\s*(?:\[|\)|,|;)/.test(tail)) {
                out.push(new Defect("D38", "warn", path, lineOf(blank, off + m.index),
                    bodyRaw(raw, off + m.index, body.slice(m.index, mEnd + 40)),
                    "deref through a SIMD pointer cast: unless the base is declared aligned this is UB -- use the unaligned load/store intrinsics"));
            }
        }
    }
});

function d39Elem(type) {
    let m = /\b__m(128|256|512)[di]?\b/.exec(type);
    if (m) return +m[1] / 8;
    m = /\b(?:u?int|float|poly|bfloat)(8|16|32|64)x(\d+)_t\b/.exec(type);
    if (m) return +m[1] * +m[2] / 8;
    m = /\b(?:u?int|float|poly)(8|16|32|64)(?:_t)?\b/.exec(type);
    if (m) return +m[1] / 8;
    if (/\b(?:char|_Bool|bool|BYTE)\b/.test(type)) return 1;
    if (/\bshort\b/.test(type)) return 2;
    if (/\b(?:long|double|size_t|ssize_t|ptrdiff_t|u?intptr_t)\b/.test(type)) return 8;
    return /\b(?:int|float|unsigned|signed)\b/.test(type) ? 4 : 0;
}
function d39Num(e, defs, depth = 0) {
    if (depth > 8 || e === undefined) return null;
    const toks = e.match(/sizeof\s*\(\s*[A-Za-z_][\w ]*\*?\s*\)|0[xX][\da-fA-F]+[uUlL]*|\d+[uUlL]*|[A-Za-z_]\w*|<<|[-+*\/()]|\S/g);
    if (!toks) return null;
    let i = 0;
    const atom = () => {
        const t = toks[i++];
        if (t === "(") { const v = shift(); if (toks[i++] !== ")") return NaN; return v; }
        if (t === "-") return -atom();
        if (t === undefined) return NaN;
        if (/^sizeof/.test(t)) return /\*\s*\)$/.test(t) ? 8 : d39Elem(t.slice(t.indexOf("("))) || NaN;
        if (/^\d/.test(t)) return Number(t.replace(/[uUlL]+$/, ""));
        if (!defs.has(t)) return NaN;
        const v = d39Num(defs.get(t), defs, depth + 1);
        return v === null ? NaN : v;
    };
    const mul = () => { let v = atom(); while (toks[i] === "*" || toks[i] === "/") { const op = toks[i++], r = atom(); v = op === "*" ? v * r : Math.trunc(v / r); } return v; };
    const add = () => { let v = mul(); while (toks[i] === "+" || toks[i] === "-") { const op = toks[i++], r = mul(); v = op === "+" ? v + r : v - r; } return v; };
    const shift = () => { let v = add(); while (toks[i] === "<<") { i++; v *= 2 ** add(); } return v; };
    const v = shift();
    return i === toks.length && Number.isFinite(v) ? v : null;
}
const d39DeclElem = (d) => (d.ptr ? 8 : d39Elem(d.type));
const D39_SSE = /(?<![\w.>])_mm(256|512)?_(store|storeu|storer|store1|stream|storel|storeh)_(ps1|pd1|ss|sd|ps|pd|ph|pi|si16|si32|si64|si128|si256|si512|ep[iu]\d+)\s*\(/g;
const D39_PAIR = /(?<![\w.>])_mm256_storeu2_m128[di]?\s*\(/g;
const D39_NEON = /(?<![\w.>])vst([1-4])(q?)_(lane_|dup_)?[usfp](\d+)(?:_x([234]))?\s*\(/g;
function d39Stores(body) {
    const out = [];
    for (const m of body.matchAll(D39_SSE)) {
        const base = m[1] ? +m[1] / 8 : 16, k = m[3];
        const w = /^store[lh]$/.test(m[2]) ? 8 : /^(?:ss|si32)$/.test(k) ? 4 : /^(?:sd|si64)$/.test(k) ? 8 : k === "si16" ? 2 : base;
        out.push([m, w, 0]);
    }
    for (const m of body.matchAll(D39_PAIR)) out.push([m, 16, 0], [m, 16, 1]);
    for (const m of body.matchAll(D39_NEON)) out.push([m, m[3] ? +m[1] * +m[4] / 8 : +m[1] * (+m[5] || 1) * (m[2] ? 16 : 8), 0]);
    return out;
}
function d39Target(e, c, upto, depth = 0) {
    if (depth > 4) return null;
    const s = e.trim();
    if (s[0] === "(" && closeParen(s, 1) === s.length) return d39Target(s.slice(1, -1), c, upto, depth + 1);
    const terms = [];
    let d = 0, from = 0, sign = 1;
    for (let i = 0; i < s.length; i++) {
        if (s[i] === "(" || s[i] === "[") d++;
        else if (s[i] === ")" || s[i] === "]") d--;
        else if (!d && i > 0 && (s[i] === "+" || s[i] === "-" && s[i + 1] !== ">")) { terms.push([sign, s.slice(from, i)]); sign = s[i] === "+" ? 1 : -1; from = i + 1; }
    }
    terms.push([sign, s.slice(from)]);
    let head = terms[0][1].trim(), cast = 0;
    const casted = CAST_HEAD.exec(head);
    if (casted) {
        cast = /\*\s*\)\s*$/.test(casted[0]) ? d39Elem(casted[0]) || 1 : 0;
        head = head.slice(casted[0].length);
        if (/\(\s*void\s*\*/.test(casted[0])) cast = 1;
    }
    let at = null, m;
    if (head[0] === "(") at = d39Target(head, c, upto, depth + 1);
    else if ((m = /^&\s*([A-Za-z_]\w*)\s*(?:\[([^\[\]]*)\])?$/.exec(head))) {
        const base = d39Target(m[1], c, upto, depth + 1);
        const k = m[2] === undefined ? 0 : d39Num(m[2], c.defs);
        at = base && { name: base.name, off: k === null || base.off === null ? null : base.off + k * base.unit, unit: base.unit };
    } else if (/^[A-Za-z_]\w*$/.test(head)) {
        const decl = c.decls.get(head) || c.globals.get(head);
        if (decl && decl.dims) at = { name: head, off: 0, unit: d39DeclElem(decl) };
        else if (decl && decl.ptr) {
            const sets = [...c.body.slice(0, upto).matchAll(R("(?<![\\w.>])" + head + "\\s*=(?!=)\\s*([^;,]+)[;,]", "g"))];
            const moved = R("(?<![\\w.>])" + head + "\\s*(?:\\+\\+|--|[-+]=)|(?:\\+\\+|--|&)\\s*" + head + "(?![\\w\\[])", "").test(c.body);
            const base = sets.length === 1 && !moved ? d39Target(sets[0][1], c, sets[0].index, depth + 1) : null;
            at = base && { name: base.name, off: base.off, unit: d39Elem(decl.type) || 1 };
        }
    }
    if (!at) return null;
    const unit = cast || at.unit;
    let off = at.off;
    for (const [sg, t] of terms.slice(1)) {
        const k = d39Num(t, c.defs);
        off = off === null || k === null ? null : off + sg * k * unit;
    }
    return { name: at.name, off, unit };
}
check("D39-simd-store-oob", "error", "SIMD store into a local array smaller than the vector", (path, raw, blank, fns, out) => {
    let defs = null, globals = null;
    for (const [, sig, , , , , body, off] of fns) {
        const stores = d39Stores(body);
        if (!stores.length) continue;
        if (!defs) {
            defs = new Map([...blank.matchAll(/^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)[ \t]+([^\n]+)$/gm)].map((x) => [x[1], x[2].trim()]));
            globals = new Map();
            for (const g of blank.matchAll(/^((?:(?:static|const|_Thread_local|__thread|extern|unsigned|signed)\s+)*[A-Za-z_]\w*(?:\s+long|\s+char|\s+int)?)\s+([A-Za-z_]\w*)\s*\[([^\]\n]*)\]/gm))
                if (!fns.some((f) => g.index >= f[7] && g.index < f[7] + f[6].length)) globals.set(g[2], { type: g[1], dims: 1, dim: g[3].trim() });
        }
        const decls = new Map();
        for (const [text] of leaves(body)) {
            const ds = declText(text);
            if (ds) for (const x of ds) if (!decls.has(x.name)) decls.set(x.name, { ...x, type: text.slice(0, x.at).replace(/[*(),=].*$/s, "") });
        }
        const shadow = fnParams(sig);
        const c = { defs, globals: new Map([...globals].filter(([k]) => !shadow.has(k))), decls, body };
        for (const [m, w, nth] of stores) {
            const open = m.index + m[0].length;
            const arg = splitTopArgs(body.slice(open, closeParen(body, open) - 1))[nth] || "";
            const at = d39Target(arg, c, m.index);
            if (!at) continue;
            const d = decls.get(at.name) || globals.get(at.name);
            const elem = d39DeclElem(d), n = d.dim ? d.dim.split(/\]\s*\[/).reduce((a, x) => { const v = d39Num(x, defs); return a === null || v === null ? null : a * v; }, 1) : null;
            if (!elem || n === null) continue;
            const total = n * elem;
            if (at.off === null ? w <= total : at.off >= 0 && at.off + w <= total) continue;
            out.push(new Defect("D39", "error", path, lineOf(blank, off + m.index),
                m[0] + at.name + "[" + n + "])",
                w + "-byte vector stored at byte " + (at.off === null ? "?" : at.off) + " of " + at.name + "[" + n + "] (" + total + " bytes)"));
        }
    }
});

check("D40-strncpy-unterminated", "warn", "strncpy with no visible NUL termination afterwards", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(/\bstrncpy\s*\(\s*(\w+)/g)) {
            const v = m[1];
            const after = body.slice(m.index + m[0].length);
            if (R("\\b" + v + "\\s*\\[[^\\]]*\\]\\s*=\\s*(?:0\\b|'[^']*'|;)", "").test(after) ||
                R("memset\\s*\\(\\s*" + v + "\\b[^)]*,\\s*0", "").test(body) ||
                R("sizeof\\s*\\(\\s*" + v + "\\s*\\)\\s*-\\s*1", "").test(after)) continue;
            out.push(new Defect("D40", "warn", path, lineOf(blank, off + m.index), "strncpy(" + v + ", ...)",
                "no visible termination of " + v + " after strncpy -- a source longer than the buffer leaves it unterminated"));
        }
    }
});

check("D41-sscanf-unbounded-s", "warn", "sscanf %s without a field width (unbounded write)", (path, raw, blank, fns, out) => {
    for (const m of raw.matchAll(/\bv?[fs]?scanf\s*\([^;]*?"((?:\\.|[^"\\])*)"/g)) {
        const fmt = m[1];
        if (/%(?:hh|h|ll|l)?(?:s|\[)/.test(fmt)) {
            out.push(new Defect("D41", "warn", path, lineOf(blank, m.index), fmt.slice(0, 60),
                "sscanf %%s without a width: unbounded copy into the target buffer (use %63s-style bounds)"));
        }
    }
});

check("D42-atoi-untrusted", "info", "atoi/atol family: no error detection (use strtol)", (path, raw, blank, fns, out) => {
    if (!NATIVE_SRC.test(path)) return;
    for (const m of blank.matchAll(/\b(atoi|atol|atoll|atof)\s*\(/g)) {
        out.push(new Defect("D42", "info", path, lineOf(blank, m.index),
            bodyRaw(raw, m.index, blank.slice(m.index, m.index + 30)),
            m[1] + "(): silent garbage on overflow/non-numeric; strtol reports both"));
    }
});

check("D43-strtok-not-r", "warn", "strtok() is not reentrant (use strtok_r)", (path, raw, blank, fns, out) => {
    for (const m of blank.matchAll(/\bstrtok\s*\(/g)) {
        out.push(new Defect("D43", "warn", path, lineOf(blank, m.index), "strtok(...)",
            "hidden global state; strtok_r is the reentrant form"));
    }
});

check("D45-int-cast-of-double", "warn", "(int) cast of a raw floating computation (UB past INT_MAX)", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(/(?:\(\s*(?:int|long(?:\s+long)?|size_t|ssize_t|unsigned(?:\s+\w+)?|u?int(?:8|16|32|64)_t)\s*\)\s*\(?|\b(?:int|long(?:\s+long)?|size_t|ssize_t|unsigned|u?int(?:8|16|32|64)_t)\s+\w+\s*=\s*)\s*(?:sqrt|pow|log|log2|log10|exp|cbrt|hypot|atof|strtod|floor|ceil|round|trunc|fmod)f?\s*\(/g)) {
            const open = m.index + m[0].length;
            emit(out, new Defect("D45", "warn", path, lineOf(blank, off + m.index),
                bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 50)),
                "(int) of an unclamped double: out-of-range conversion is UB -- wrap in floor()/lround() with a range test"),
            { body, at: m.index, expr: body.slice(open, closeParen(body, open) - 1), fn: (/(\w+)\s*\($/.exec(m[0]) || [])[1] });
        }
    }
    d45FloatExpr(path, raw, blank, fns, out);
});

function d45FloatExpr(path, raw, blank, fns, out) {
    for (const [, sig, , , , , body, off] of fns) {
        const dm = declsOf(body);
        const prm = fnParams(sig);
        for (const m of body.matchAll(/\(\s*(?:int|long(?:\s+long)?|size_t|ssize_t|unsigned(?:\s+\w+)?|u?int(?:8|16|32|64)_t)\s*\)\s*\(/g)) {
            const open = m.index + m[0].length;
            const e = body.slice(open, closeParen(body, open) - 1);
            if (/\b(?:lround|llround|lrint|llrint|floor|ceil|round|trunc)\s*\(/.test(e)) continue;
            const lit = /(?:^|[^\w.])(?:\d+\.\d*|\.\d+)(?:[eE][-+]?\d+)?[fF]?(?![\w.])|\b\d+[eE][-+]?\d+\b/.test(e);
            const dbl = [...e.matchAll(/\b([A-Za-z_]\w*)\b(?!\s*\()/g)].some((x) => { const d = dm.get(x[1]); return d && /^(?:double|float|long\s+double)$/.test(d.type) && !d.ptr && !d.dims; });
            if (!lit && !dbl) continue;
            emit(out, new Defect("D45", "info", path, lineOf(blank, off + m.index),
                bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 50)),
                "(int) of a floating expression: out-of-range conversion is UB -- range-test first or use lround()"),
            { body, at: m.index, expr: e });
        }
    }
}

stage("D45", "bounded-fmod", (c) => c.fn === "fmod" && /,\s*(\d+(?:\.\d*)?)\s*$/.test(c.expr) && Number(/,\s*(\d+(?:\.\d*)?)\s*$/.exec(c.expr)[1]) <= 2e9);
stage("D45", "range-tested", (c) => {
    const ids = new Set([...c.expr.matchAll(/(?<![\w.>])([A-Za-z_]\w*)\b(?!\s*\()/g)].map((x) => x[1]).filter((x) => !/^(?:sizeof|NULL|true|false|M_\w+|INT\w*|UINT\w*|DBL_\w+|FLT_\w+)$/.test(x)));
    if (!ids.size) return false;
    const before = c.body.slice(0, c.at);
    for (const id of ids) {
        const e = id.replace(/[$]/g, "\\$&");
        if (R("(?<![\\w.>])" + e + "\\s*(?:<=?|>=?)\\s*[-+(\\w.]|[-+)\\w.]\\s*(?:<=?|>=?)\\s*" + e + "\\b|\\bis(?:finite|nan|inf)\\s*\\(\\s*" + e + "\\s*\\)|(?<![\\w.>])" + e + "\\s*=\\s*(?:fminf?|fmaxf?|clamp\\w*|dyn_clamp\\w*)\\s*\\(", "").test(before)) return true;
    }
    return false;
});

const TOCSTRING_CALL = /\b(?:JS_ToCString(?:Len2?)?|JS_AtomToCString|dyn_nat_cstring_nonul(?:_len)?)\s*\(/g;
function d48Lvalue(prefix) {
    const m = /(?:^|[;{}(,?:]|\bchar\s*\*|\bconst\s+char\s*\*)\s*(\**\s*[A-Za-z_][\w.]*(?:\s*(?:->|\.)\s*\w+|\s*\[[^\]]*\])*)\s*=\s*(?:[^=;?]*\?\s*)?(?:\(\s*(?:const\s+)?char\s*\*\s*\)\s*)?$/.exec(prefix);
    return m ? m[1].replace(/\s+/g, "") : null;
}
function d48Exits(stmt) {
    return /^\s*(?:\{[^}]*?)?\b(?:return|goto|JS_Throw\w*|abort|exit|\w+_fail|\w*fatal)\b|\bJS_GetException\s*\(|\b(?:bad|err|error|fail|failed|rc|ret|r|status)\s*=\s*(?:-?1|true|TRUE)\s*;/.test(stmt.slice(0, 400));
}
function d48BlockEnd(body, from, levels) {
    let depth = 0;
    for (let i = from; i < body.length; i++) {
        if (body[i] === "{") depth++;
        else if (body[i] === "}" && --depth < 0) {
            if (--levels === 0) return i;
            depth = 0;
        }
    }
    return body.length;
}
check("D48-tocstring-null-pending", "warn", "JS_ToCString result tolerated as NULL (if (s), s && ..., s ? s : ...) or used unchecked: NULL means a pending exception the code then carries", (path, raw, blank, fns, out) => {
    for (const [, , , , , , body, off] of fns) {
        for (const m of body.matchAll(TOCSTRING_CALL)) {
            const st = Math.max(body.lastIndexOf(";", m.index), body.lastIndexOf("{", m.index), body.lastIndexOf("}", m.index)) + 1;
            const prefix = body.slice(st, m.index);
            if (/^\s*return\b/.test(prefix)) continue;
            const end = closeParen(body, m.index + m[0].length);
            const args = splitTopArgs(body.slice(m.index + m[0].length, end - 1));
            const lv = d48Lvalue(prefix);
            let kind = null;
            if (!lv) {
                kind = /\(\s*$/.test(prefix) && !/\b(?:if|while)\s*\(\s*!?\s*\(?\s*$/.test(prefix) ? "used unchecked" : null;
            } else {
                const q = reEscape(lv).replace(/->/g, "\\s*->\\s*").replace(/\\\./g, "\\s*\\.\\s*").replace(/^(\\\*)+/, (x) => x.replace(/\\\*/g, "\\*\\s*"));
                const condAssign = R("!\\s*\\(\\s*" + q + "\\s*=\\s*$", "").test(prefix.replace(/\(\s*(?:const\s+)?char\s*\*\s*\)\s*$/, ""));
                const restFrom = condAssign ? end : body.indexOf(";", end) + 1;
                const rest = body.slice(restFrom);
                if (condAssign) {
                    const ifStart = body.lastIndexOf("if", m.index);
                    const ce = closeParen(body, body.indexOf("(", ifStart) + 1);
                    if (!d48Exits(body.slice(ce))) kind = "tolerated as NULL";
                } else {
                    const u = R("(?<![\\w>.])" + q + "(?![\\w])", "").exec(rest);
                    if (!u) continue;
                    const before = rest.slice(Math.max(0, u.index - 40), u.index), after = rest.slice(u.index + u[0].length, u.index + u[0].length + 40);
                    if (/\breturn\s*$/.test(before) && /^\s*(?:;|\?[^:;]*:\s*-\s*\d+\s*;)/.test(after)) continue;
                    const nullTest = /!\s*$/.test(before) || /^\s*==\s*(?:NULL|0)\b/.test(after);
                    if (nullTest && /\bif\s*\([^;{]*$/.test(before + " ")) {
                        const ifAt = restFrom + rest.lastIndexOf("if", u.index);
                        const ce = closeParen(body, body.indexOf("(", ifAt) + 1);
                        if (!d48Exits(body.slice(ce))) kind = "tolerated as NULL";
                    } else if (nullTest) {
                        continue;
                    } else if (/\bif\s*\(\s*$/.test(before) || /^\s*(?:&&|\?|!=\s*NULL)/.test(after) || /\|\|\s*$/.test(before)) {
                        kind = "tolerated as NULL";
                    } else if (/^\s*\)/.test(after) && /\bJS_FreeCString\s*\(\s*\w+\s*,\s*$/.test(before)) {
                        continue;
                    } else {
                        kind = "used unchecked";
                    }
                }
            }
            if (!kind) continue;
            emit(out, new Defect("D48", "warn", path, lineOf(blank, off + m.index),
                bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 60)),
                kind === "used unchecked" ? "JS_ToCString result used without a NULL check (NULL = pending exception, then a NULL deref)" : "JS_ToCString NULL is tolerated: the function carries on with the exception pending"),
                { q: lv ? reEscape(lv) : null, arg: (args[args.length - 1] || "").trim(), head: body.slice(0, m.index), tail: body.slice(end, d48BlockEnd(body, end, 2)), body, at: m.index });
        }
    }
});
stage("D48", "known-string", (c) => {
    if (!/^[\w.\->\[\]]+$/.test(c.arg)) return false;
    const h = c.head.slice(-600), a = reEscape(c.arg);
    if (R("(?<!!\\s*)JS_IsString\\s*\\(\\s*" + a + "\\s*\\)", "").test(h)) return true;
    for (const m of h.matchAll(R("\\bif\\s*\\(\\s*!\\s*JS_IsString\\s*\\(\\s*" + a + "\\s*\\)\\s*\\)", "g")))
        if (d48Exits(h.slice(m.index + m[0].length))) return true;
    return false;
});
stage("D48", "exception-settled", (c) => /\b(?:JS_GetException|JS_HasException|JS_Throw|js_drop_catchable_exception|\w+_take_exc(?:eption)?)\s*\(/.test(c.tail));
stage("D48", "later-exit-test", (c) => {
    if (!c.q) return false;
    for (const m of c.tail.matchAll(R("\\bif\\s*\\(", "g"))) {
        const ce = closeParen(c.tail, m.index + m[0].length);
        if (R("!\\s*" + c.q + "(?![\\w])", "").test(c.tail.slice(m.index, ce)) && d48Exits(c.tail.slice(ce))) return true;
    }
    return false;
});

function stmtPath(body, pos) {
    const path = [];
    let x = parseStmts(body);
    for (;;) {
        const kids = stmtKids(x), i = kids.findIndex((y) => y.at <= pos && pos < (y.end || 0));
        if (i < 0) return path;
        path.push({ parent: x, i, node: kids[i] });
        x = kids[i];
    }
}
const D48_THROWS = /\bJS_Throw\w*\s*\(/;
const D48_FAIL_EXIT = /^(?:return\s*(?:JS_EXCEPTION|-\s*1|NULL)\s*;|goto\s+\w+\s*;)/;
const nodeText = (body, x) => body.slice(x.at, x.end || x.at);
stage("D48", "both-paths-fail", (c) => {
    if (!c.q) return false;
    const test = R("\\bif\\s*\\(\\s*" + c.q + "\\s*\\)", "");
    const after = c.body.slice(c.at);
    const u = R("(?<![\\w>.])" + c.q + "(?!\\w)", "").exec(after.slice(after.indexOf(";") + 1));
    if (!u) return false;
    const pos = c.at + after.indexOf(";") + 1 + u.index;
    const path = stmtPath(c.body, pos);
    for (let k = path.length - 1; k >= 0; k--) {
        const { parent, i, node } = path[k];
        if (!parent.list) continue;
        const text = nodeText(c.body, node);
        const direct = node.k === "if" ? node.a.list || [node.a] : [];
        const isIf = node.k === "if" && !node.b && test.test(text) && direct.some((x) => x.k === "" && /^JS_Throw\w*\s*\(/.test(nodeText(c.body, x).trim()));
        const isThrow = node.k === "" && D48_THROWS.test(text);
        if (!isIf && !isThrow) return false;
        for (let j = i + 1; j < parent.list.length; j++) {
            const t = nodeText(c.body, parent.list[j]).trim();
            if (D48_FAIL_EXIT.test(t)) return true;
            if (!/^(?:if\s*\([^()]*\)\s*)?(?:JS_Free\w*|js_free|free)\s*\([^;]*\)\s*;$/.test(t)) return false;
        }
        return false;
    }
    return false;
});
stage("D48", "error-flag", (c) => {
    if (!c.q) return false;
    const re = R("\\bif\\s*\\(\\s*!\\s*" + c.q + "\\s*\\)\\s*\\{?\\s*(\\w+)\\s*=\\s*-\\s*1\\s*;\\s*\\}?", "");
    const m = re.exec(c.body.slice(c.at));
    if (!m || /[{}]/.test(c.body.slice(c.at, c.at + m.index).replace(/\{[^{}]*\}/g, ""))) return false;
    const x = m[1];
    if (!R("\\breturn\\s+" + x + "\\s*;\\s*\\}?\\s*$", "").test(c.body)) return false;
    const set = c.at + m.index;
    const own = stmtPath(c.body, set + m[0].indexOf("if")).map((q) => q.node).filter((q) => q.k === "if").pop();
    if (!own) return false;
    for (const w of c.body.slice(set + m[0].length).matchAll(R("(?<![\\w.>])" + x + "\\s*(?:=(?!=)|\\+\\+|--|[-+|&]=)", "g"))) {
        const p = set + m[0].length + w.index;
        if (!own.b || p < own.b.at || p >= own.b.end) return false;
    }
    const loop = stmtPath(c.body, c.at).reverse().find((p) => p.node.k === "for" || p.node.k === "while");
    return !loop || R("\\b" + x + "\\b", "").test(loop.node.c);
});

const GETPROP_CALL = /\bJS_GetProperty(?:Str|Uint32|Int64|Value|Internal|Internal2)?\s*\(/g;
const D49_PROPAGATES = /^(?:JS_To(?:Int32|Int64|Uint32|Index|Float64|Number|Numeric|BigInt64|BigInt|Int32Clamp|Int64Clamp|Int32Sat|Int64Sat|CStringLen2|CStringLen|CString|String|Object|PropertyKey|ArrayLengthFree|LengthFree)(?:Free)?|JS_GetProperty(?:Str|Uint32|Int64|Value|Internal|Internal2)?|JS_IsException|js_get_length(?:32|64)|dyn_nat_cstring_nonul(?:_idl|_len)?|JS_Throw|string_buffer_concat_value(?:_free)?|wst_slot)$/;
function d49Lvalue(prefix) {
    const m = /(?:^|[;{}(),]|\belse|\b[A-Za-z_]\w*\s)\s*(\**\s*[A-Za-z_][\w.]*(?:\s*(?:->|\.)\s*\w+|\s*\[[^\]]*\])*)\s*=(?!=)\s*(?:[^;]*?[?:]\s*)?$/.exec(prefix);
    return m ? m[1].replace(/\s+/g, "") : null;
}
function d49Callee(text) {
    let d = 0;
    for (let i = text.length - 1; i >= 0; i--) {
        const c = text[i];
        if (c === ")") d++;
        else if (c === "(") {
            if (d === 0) {
                const m = /([A-Za-z_]\w*)\s*$/.exec(text.slice(0, i));
                return m ? m[1] : "";
            }
            d--;
        }
    }
    return null;
}
function d49Kind(callee) {
    if (callee === null) return "used";
    if (D49_PROPAGATES.test(callee)) return null;
    if (callee === "JS_ToBool" || callee === "JS_ToBoolFree") return "JS_ToBool";
    if (/^JS_Is\w+$/.test(callee) || /^JS_VALUE_GET_TAG$/.test(callee)) return "type-test";
    if (callee === "JS_FreeValue" || callee === "JS_FreeValueRT") return "discarded";
    if (/^(?:if|while|switch|return|sizeof)$/.test(callee)) return "used";
    return "passed:" + callee;
}
const D49_MSG = {
    used: "JS_GetProperty* result used before a JS_IsException check: a throwing getter or Proxy trap is ignored and its error stays pending",
    "JS_ToBool": "JS_GetProperty* result fed to JS_ToBool unchecked: the exception turns into true (-1) and stays pending",
    "type-test": "JS_GetProperty* result type-tested before a JS_IsException check: the getter's error is read as a wrong/absent value (or replaced by a new TypeError)",
    discarded: "JS_GetProperty* result freed without a JS_IsException check: the getter's error stays pending",
    passed: "JS_GetProperty* result passed on without a JS_IsException check: the callee receives JS_EXCEPTION as a value",
};
function d49Internal(recv, sig, head) {
    if (/^(?:func_)?data\s*\[\s*\d+\s*\]$/.test(recv)) return true;
    if (recv === "data" && /\b\w+\s+data\s*,\s*int\s+magic\s*,\s*int\s+is_reject\b/.test(sig)) return true;
    if (!/^[A-Za-z_]\w*$/.test(recv)) return false;
    let last = null;
    for (const a of head.matchAll(R("(?<![\\w>.])" + recv + "\\s*=(?!=)\\s*([^;]*);", "g"))) last = a[1];
    return last !== null && /^(?:\([^()]*\)\s*)?JS_NewObjectProto\w*\s*\(\s*ctx\s*,\s*JS_NULL\b/.test(last.trim());
}
check("D49-getprop-exception-unchecked", "warn", "JS_GetProperty* result used, converted or passed on without a JS_IsException check (a throwing getter/Proxy trap is swallowed or replaced)", (path, raw, blank, fns, out) => {
    for (const [, sig, , , , , body, off] of fns) {
        for (const m of body.matchAll(GETPROP_CALL)) {
            const st = Math.max(body.lastIndexOf(";", m.index), body.lastIndexOf("{", m.index), body.lastIndexOf("}", m.index)) + 1;
            const prefix = body.slice(st, m.index);
            if (/\breturn\s*$/.test(prefix) || /^\s*#/.test(prefix)) continue;
            const eol = raw.indexOf("\n", off + m.index);
            if (/\\\s*$/.test(raw.slice(off + m.index, eol < 0 ? raw.length : eol))) continue;
            const end = closeParen(body, m.index + m[0].length);
            const recv = (splitTopArgs(body.slice(m.index + m[0].length, end - 1))[1] || "").trim();
            const lv = d49Lvalue(prefix);
            let kind, q = null, useAt = m.index, callee = null, ustmt = body.slice(st, body.indexOf(";", end) + 1);
            if (!lv) {
                kind = d49Kind(callee = d49Callee(prefix));
            } else {
                q = reEscape(lv).replace(/->/g, "\\s*->\\s*").replace(/\\\./g, "\\s*\\.\\s*").replace(/^(\\\*)+/, (x) => x.replace(/\\\*/g, "\\*\\s*"));
                const restFrom = body.indexOf(";", end) + 1;
                if (!restFrom) continue;
                const rest = body.slice(restFrom);
                const u = R("(?<![\\w>.])" + q + "(?![\\w])", "").exec(rest);
                if (!u) continue;
                useAt = restFrom + u.index;
                const after = rest.slice(u.index + u[0].length);
                if (/^\s*=(?!=)/.test(after)) continue;
                const ust = Math.max(rest.lastIndexOf(";", u.index), rest.lastIndexOf("{", u.index), rest.lastIndexOf("}", u.index)) + 1;
                const upre = rest.slice(ust, u.index);
                if (/\breturn\s*$/.test(upre)) continue;
                const stmtEnd = rest.indexOf(";", u.index), brace = rest.indexOf("{", u.index);
                const stmt = rest.slice(ust, Math.min(stmtEnd < 0 ? rest.length : stmtEnd, brace < 0 ? rest.length : brace));
                if (R("\\bJS_IsException\\s*\\(\\s*" + q + "\\s*\\)", "").test(stmt)) continue;
                ustmt = stmt;
                const lv2 = d49Lvalue(upre);
                if (lv2 && /^\s*[;,)]/.test(after)) kind = "copied";
                else kind = d49Kind(callee = d49Callee(upre));
                if (kind === "copied") continue;
            }
            if (!kind) continue;
            const k = kind.startsWith("passed:") ? "passed" : kind;
            const internal = d49Internal(recv, sig, body.slice(0, m.index));
            emit(out, new Defect("D49", TESTS_DIR.test(relp(path)) || internal ? "info" : "warn", path, lineOf(blank, off + m.index),
                bodyRaw(raw, off + m.index, body.slice(m.index, end)),
                D49_MSG[k] + (k === "passed" ? " (" + kind.slice(7) + ")" : "") + (internal ? " [internal receiver: OOM-only]" : "")),
                { q, kind, callee, recv, ustmt, head: body.slice(0, m.index), tail: body.slice(useAt, d48BlockEnd(body, useAt, 2)) });
        }
    }
});
function d49NextUse(c) {
    const re = R("(?<![\\w>.])" + c.q + "(?![\\w])", "g");
    let m, n = 0;
    while ((m = re.exec(c.tail))) {
        if (n++ === 0) continue;
        const pre = c.tail.slice(0, m.index);
        const ust = Math.max(pre.lastIndexOf(";"), pre.lastIndexOf("{"), pre.lastIndexOf("}")) + 1;
        const callee = d49Callee(pre.slice(ust));
        if (callee === "JS_IsUndefined" || callee === "JS_IsNull" || callee === "JS_FreeValue") continue;
        if (/^\s*=(?!=)/.test(c.tail.slice(m.index + m[0].length))) continue;
        return callee;
    }
    return null;
}
stage("D49", "absent-gate-then-convert", (c) => {
    if (!c.q || (c.callee !== "JS_IsUndefined" && c.callee !== "JS_IsNull")) return false;
    const n = d49NextUse(c);
    return n !== null && D49_PROPAGATES.test(n);
});
stage("D49", "tobool-sign-tested", (c) => {
    if (c.kind !== "JS_ToBool") return false;
    const m = /^[^;]*?(?:^|[^\w>.])([A-Za-z_]\w*)\s*=\s*JS_ToBool(?:Free)?\s*\(/.exec(c.ustmt || "");
    return !!m && R("\\b" + m[1] + "\\s*<\\s*0\\b", "").test(c.tail);
});
stage("D49", "helper-then-has-exception", (c) => {
    if (c.kind === "type-test" || c.kind === "used") return false;
    const i = c.tail.search(/\bif\s*\(/);
    if (i < 0 || /[{}]/.test(c.tail.slice(0, i))) return false;
    const ce = closeParen(c.tail, c.tail.indexOf("(", i) + 1);
    return /\bJS_HasException\s*\(/.test(c.tail.slice(i, ce));
});

const GETEXC_CALL = /\bJS_GetException\s*\(/g;
const UNCATCHABLE_TEST = /\b(?:JS_HasUncatchableException|js_exception_uncatchable)\s*\(/;
const D50_MACRO = /^[ \t]*#[ \t]*define[ \t]+(\w+)(?:[^\n]*\\[ \t\r]*\n)*[^\n]*/gm;
const D50_NOT_FALLIBLE = new Set(["if", "while", "for", "switch", "return", "sizeof", "unlikely", "likely", "defined", "assert",
    "JS_IsException", "JS_IsUndefined", "JS_IsNull", "JS_IsObject", "JS_IsString", "JS_IsNumber", "JS_IsBool", "JS_IsUninitialized",
    "JS_IsError", "JS_IsFunction", "JS_HasException", "JS_FreeValue", "JS_FreeValueRT", "JS_FreeCString", "JS_FreeAtom", "JS_FreeAtomRT",
    "JS_DupValue", "JS_DupValueRT", "js_free", "js_free_rt", "free", "JS_GetRuntime", "JS_GetContextOpaque", "JS_GetOpaque",
    "JS_VALUE_GET_TAG", "JS_VALUE_GET_PTR", "JS_VALUE_GET_OBJ", "JS_VALUE_GET_INT", "JS_VALUE_GET_BOOL", "JS_MKPTR", "JS_MKVAL",
    "strerror", "dyn_errstr", "fprintf", "printf", "snprintf", "vsnprintf", "fputs", "fputc", "fflush", "memcpy", "memmove", "memset", "memcmp",
    "strlen", "strcmp", "strncmp", "strchr", "abort", "exit"]);
const D50_OWN_THROW = /^(?:JS_Throw\w*|js_throw\w*|JS_GetArrayBuffer|JS_GetArrayBufferView|JS_GetTypedArrayBuffer|JS_GetUint8Array|JS_GetOpaque2|JS_GetTypedArrayType)$/;
const D50_ALLOC_ONLY = /^(?:JS_NewObject\w*|JS_NewArray\w*|JS_NewString\w*|JS_NewAtom\w*|JS_NewArrayBuffer\w*|JS_NewUint8Array\w*|JS_NewTypedArray\w*|JS_NewError|JS_NewCFunction\w*|JS_NewBigInt\w*|JS_NewDate|JS_NewSymbol\w*|JS_NewClassObject|JS_NewPlainObject\w*|JS_ConcatStrings|js_new_string\w*|js_malloc\w*|js_mallocz\w*|js_realloc\w*|js_strdup\w*|js_strndup|js_allocate_fast_array|JS_NewInt64|JS_NewFloat64|JS_NewUint32|JS_AtomToString|JS_AtomToValue|JS_NewAtomString|dyn_nat_u8_copy|sq_grow|sq_push|sq_push_t)$/;
function d50Calls(text) {
    const r = [];
    for (const m of text.matchAll(/\b([A-Za-z_]\w*)\s*\(/g)) if (!D50_NOT_FALLIBLE.has(m[1])) r.push(m[1]);
    return r;
}
function d50Encloses(between) {
    const t = between.replace(/^\s+/, "");
    let depth = 0, par = 0;
    if (t[0] === "{") {
        for (const ch of t) {
            if (ch === "{") depth++;
            else if (ch === "}" && --depth === 0) return false;
        }
        return true;
    }
    for (const ch of t) {
        if (ch === "(") par++;
        else if (ch === ")") par--;
        else if (ch === ";" && par === 0) return false;
        else if (ch === "{" || ch === "}") return false;
    }
    return true;
}
function d50Failing(head) {
    const w = head.slice(-700);
    const ifs = [...w.matchAll(/\bif\s*\(/g)];
    for (let i = ifs.length - 1; i >= 0; i--) {
        const ce = closeParen(w, ifs[i].index + ifs[i][0].length);
        if (ce > w.length) continue;
        const between = w.slice(ce);
        if (!d50Encloses(between)) continue;
        const cond = w.slice(ifs[i].index + ifs[i][0].length, ce - 1);
        const calls = d50Calls(cond);
        if (calls.length) return { callee: calls[0], cond };
        const v = /JS_IsException\s*\(\s*([\w.\->]+)\s*\)|!\s*([\w.\->]+)|([\w.\->]+)\s*(?:<\s*0|==\s*(?:NULL|-1|0)\b|!=\s*0)/.exec(cond);
        const name = v && (v[1] || v[2] || v[3]);
        if (!name) break;
        const pre = w.slice(0, ifs[i].index);
        let callee = null;
        for (const a of pre.matchAll(R("(?<![\\w>.])" + reEscape(name) + "\\s*=(?!=)\\s*(?:\\([^()]*\\)\\s*)?([A-Za-z_]\\w*)\\s*\\(", "g"))) callee = a[1];
        if (callee) return { callee, cond };
        break;
    }
    const all = d50Calls(w);
    return { callee: all.length ? all[all.length - 1] : null, cond: "" };
}
const D50_USER = /\b(?:JS_Call\w*|JS_Invoke\w*|JS_Eval\w*|JS_GetProperty\w*|JS_SetProperty\w*|JS_ToString\w*|JS_ToCString\w*|dyn_nat_cstring_nonul\w*|JS_ToNumber\w*|JS_ToInt\w*|JS_ToFloat64|JS_ToIndex|JS_ToObject|JS_ToPropertyKey)\s*\(/;
const D50_TEST_CALL = "(?:JS_HasUncatchableException|js_exception_uncatchable)\\s*\\([^()]*\\)";

function topAtoms(text) {
    let t = text.trim();
    while (t.startsWith("(") && closeParen(t, 1) === t.length) t = t.slice(1, -1).trim();
    const out = [], ops = new Set();
    let d = 0, from = 0;
    for (let i = 0; i < t.length; i++) {
        const c = t[i];
        if (c === "(" || c === "[") d++;
        else if (c === ")" || c === "]") d--;
        else if (!d && (t.startsWith("&&", i) || t.startsWith("||", i))) {
            ops.add(t.slice(i, i + 2));
            out.push(t.slice(from, i).trim());
            from = i + 2;
            i++;
        }
    }
    out.push(t.slice(from).trim());
    return { atoms: out, or: ops.has("||"), and: ops.has("&&") };
}

function d50Safe(body) {
    const flags = [...body.matchAll(R("\\b([A-Za-z_]\\w*)\\s*=\\s*" + D50_TEST_CALL, "g"))].map((m) => m[1]).filter((x) => R("\\b(?:if|while)\\s*\\([^;{}]*\\b" + x + "\\b|\\b" + x + "\\s*(?:\\?|&&|\\|\\|)", "").test(body));
    const test = new RegExp("^(?:unlikely\\s*\\()?\\s*(?:" + D50_TEST_CALL + flags.map((x) => "|" + x + "(?![\\w(])").join("") + ")");
    const ternary = R(D50_TEST_CALL + "\\s*\\)?\\s*\\?", "");
    const assigned = R("=\\s*" + D50_TEST_CALL + "\\s*[;,]", "");
    const bad = new Set(), all = new Set();
    const norm = (t) => t.replace(/\s+/g, "");
    const pending = new Set();
    for (const m of body.matchAll(/(?<![\w>.])([A-Za-z_]\w*)\s*=\s*(?:\([^()]*\)\s*)?(?:JS_Call\w*|JS_Invoke\w*|JS_Eval\w*|JS_GetProperty\w*|JS_SetProperty\w*|JS_ToString\w*|JS_ToCString\w*|JS_ToNumber\w*|JS_ToInt\w*|JS_ToFloat64|JS_ToIndex|JS_ToObject|JS_ToPropertyKey)\s*\(/g)) pending.add(m[1]);
    const failsAfterCall = (c) => D50_USER.test(c) || /\bJS_HasException\s*\(/.test(c) || [...pending].some((v) => R("JS_IsException\\s*\\(\\s*" + v + "\\s*\\)|(?<![\\w>.])" + v + "\\s*<\\s*0|!\\s*" + v + "\\b", "").test(c));
    pathWalk(body, {
        start: ["0"],
        stmt: (text, st, at) => {
            let cur = st;
            if (flags.length && assigned.test(text)) cur = new Set(["ok"]);
            const gated = ternary.test(text);
            for (const m of text.matchAll(/\bJS_GetException\s*\(/g)) {
                all.add(at + m.index);
                const merged = cur.has("unc") && [...cur].some((x) => x !== "unc");
                if (!gated && (merged || [...cur].some((x) => x !== "ok" && x !== "unc" && x !== "dirty"))) bad.add(at + m.index);
            }
            const bare = /^\s*(?:\(\s*void\s*\)\s*)?(?=(?:JS_Call|JS_Invoke|JS_Eval|JS_SetProperty)\w*\s*\()/.test(text);
            if (bare) return new Set(["0"]);
            return D50_USER.test(text) && cur.has("ok") ? new Set([...cur].map((x) => (x === "ok" ? "dirty" : x))) : cur;
        },
        cond: (text, st) => {
            const key = "if:" + norm(text.split("&&")[0]);
            const keyed = st.has(key);
            if (keyed) st = new Set([...st].map((x) => (x === key ? "ok" : x)));
            if (!UNCATCHABLE_TEST.test(text) && !flags.some((x) => text.includes(x)))
                return [!keyed && st.has("dirty") && failsAfterCall(text) ? new Set([...st].map((x) => (x === "dirty" ? "0" : x))) : st, st];
            const { atoms, or, and } = topAtoms(text);
            const truths = atoms.map((raw) => {
                let atom = raw.trim(), neg = false;
                while (/^!(?!=)/.test(atom)) { neg = !neg; atom = atom.slice(1).trim(); }
                while (atom.startsWith("(") && closeParen(atom, 1) === atom.length) atom = atom.slice(1, -1).trim();
                return test.test(atom) ? neg : null;
            });
            const ok = new Set(["ok"]), unc = new Set(["unc"]);
            let yes = st, no = st;
            const i = truths.findIndex((x) => x !== null);
            if (i < 0 || (or && and)) return [st, st];
            const neg = truths[i];
            if (!or) yes = neg ? ok : unc;
            else if (truths.every((x) => x === true)) yes = ok;
            if (!and) no = neg ? unc : ok;
            else if (atoms.length === 2 && !neg) no = new Set(["if:" + norm(atoms[1 - i])]);
            return [yes, no];
        },
        exit: () => {},
    });
    return new Set([...all].filter((x) => !bad.has(x)));
}

check("D50-uncatchable-swallowed", "error", "native takes or clears the pending exception (JS_GetException) without testing JS_HasUncatchableException / js_exception_uncatchable first: an interrupt becomes catchable or vanishes", (path, raw, blank, fns, out) => {
    const p = path.replaceAll("\\", "/");
    if (!/(?:^|\/)src\//.test(p) || /\/src\/fuzz\//.test(p) || /\/src\/dyna-(?:cli|bench)\.c$/.test(p)) return;
    for (const m of blank.matchAll(D50_MACRO)) {
        if (m[1] === "JS_GetException" || !/\bJS_GetException\s*\(/.test(m[0]) || UNCATCHABLE_TEST.test(m[0])) continue;
        out.push(new Defect("D50", "error", path, lineOf(blank, m.index), bodyRaw(raw, m.index, m[0].slice(0, 60)),
            "macro " + m[1] + " takes the pending exception without an uncatchable test"));
    }
    for (const [, , , , , , body, off] of fns) {
        const takes = [...body.matchAll(GETEXC_CALL)];
        if (!takes.length) continue;
        const safe = d50Safe(body);
        for (const m of takes) {
            const head = body.slice(0, m.index);
            if (safe.has(m.index)) continue;
            const f = d50Failing(head);
            emit(out, new Defect("D50", "error", path, lineOf(blank, off + m.index),
                bodyRaw(raw, off + m.index, body.slice(m.index, m.index + 60)),
                "JS_GetException without an uncatchable test: an uncatchable interrupt becomes a value or is dropped"),
                { callee: f.callee, head });
        }
    }
});
stage("D50", "own-throw", (c) => !!c.callee && D50_OWN_THROW.test(c.callee));
stage("D50", "allocation-only", (c) => !!c.callee && D50_ALLOC_ONLY.test(c.callee));
stage("D50", "known-string", (c) => {
    if (!c.callee || !/^JS_ToCString(?:Len2?)?$/.test(c.callee)) return false;
    const m = [...c.head.matchAll(/\bJS_ToCString(?:Len2?)?\s*\(([^;]*?)\)\s*;?/g)].pop();
    if (!m) return false;
    const args = splitTopArgs(m[1]);
    const a = (args[args.length - 1] || "").trim();
    if (!/^[\w.\->\[\]]+$/.test(a)) return false;
    return R("(?<!!\\s*)JS_IsString\\s*\\(\\s*" + reEscape(a) + "\\s*\\)", "").test(c.head.slice(-900));
});

check("D51-promise-settle-dropped", "error", "JS_PromiseSettle result discarded: -1 leaves an out-of-memory or uncatchable exception pending (check it, or settle through dyn_settle, which drops only a catchable one)", (path, raw, blank, fns, out) => {
    for (const m of blank.matchAll(/(?:^|[;{}:)]|\belse)[ \t\n]*(?:\(\s*void\s*\)\s*)?\bJS_PromiseSettle\s*\(/g)) {
        const at = m.index + m[0].indexOf("JS_PromiseSettle");
        if (m[0][0] === ")") {
            const before = blank.slice(Math.max(0, at - 300), at).replace(/\(\s*void\s*\)\s*$/, "").replace(/\s+$/, "");
            let k = before.length - 1, d = 0;
            for (; k >= 0; k--) {
                if (before[k] === ")") d++;
                else if (before[k] === "(" && --d === 0) break;
            }
            if (k < 0 || !/\b(?:if|while|for)\s*$/.test(before.slice(0, k))) continue;
        }
        out.push(new Defect("D51", "error", path, lineOf(blank, at), bodyRaw(raw, at, blank.slice(at, at + 60)),
            "the -1 result is dropped and its pending exception outlives the call"));
    }
});

const OUT_ALLOCATORS = "(?:malloc|calloc|realloc|reallocarray|aligned_alloc|strdup|strndup|js_malloc|js_mallocz|js_malloc_rt|js_mallocz_rt|js_realloc2?|js_strdup|js_strndup)";
const D47_STATUS = /^(?:rc\d?|ret\w*|r|rv|err\w*|e|status|st|code|bad|fail\w*|res)$/;
const OUT_FREES = /free|destroy|delete|release|dispose|drop|clear|cleanup|unref|reset/i;
function outparams(sig) {
    const i = sig.indexOf("(");
    const names = [];
    if (i < 0) return names;
    for (const tok of sig.slice(i + 1, sig.lastIndexOf(")")).split(",")) {
        if ((tok.match(/\*/g) || []).length >= 2) {
            const parts = tok.replaceAll("*", " ").split(/\s+/).filter(Boolean);
            if (parts.length) names.push(pyStrip(parts[parts.length - 1], "[]0123456789 "));
        }
    }
    return names;
}
function d47Split(c, op) {
    const out = [];
    let d = 0, from = 0;
    for (let i = 0; i < c.length; i++) {
        if (c[i] === "(" || c[i] === "[") d++;
        else if (c[i] === ")" || c[i] === "]") d--;
        else if (!d && c[i] === op && c[i + 1] === op) { out.push(c.slice(from, i)); from = i + 2; i++; }
    }
    out.push(c.slice(from));
    return out.map((x) => condAtom(x));
}
function d47Leaks(body, outs, freers, isError) {
    const P = "(" + outs.map(reEsc).join("|") + ")";
    const LV = "(?:\\*\\s*" + P + "|\\(\\s*\\*\\s*" + P + "\\s*\\)|" + P + "\\s*\\[\\s*0\\s*\\])";
    const EVENT = R("(?<![\\w.>\\]\\)] ?)" + LV + "\\s*=(?!=)|(?<![\\w.>])(posix_memalign|asprintf|vasprintf)\\s*\\(\\s*(?:\\([^()]*\\)\\s*)?" + P + "\\s*,|(?<![\\w.>])([A-Za-z_]\\w*)\\s*\\(|(?<![\\w.]|->|^\\s*\\*\\s?)\\b([A-Za-z_]\\w*)\\s*=(?!=)", "g");
    const ALLOC = R("^(?:\\([^()]*\\)\\s*)?" + OUT_ALLOCATORS + "\\s*\\(", "");
    const lv = R("^" + LV + "$", "");
    const dec = (s) => new Set(s ? s.split("\u0001") : []);
    const enc = (e) => [...e].sort().join("\u0001");
    const cap = (set) => {
        if (set.size <= 32) return set;
        const groups = new Map();
        for (const s of set) {
            const e = dec(s), sig = [...e].filter((k) => k.startsWith("N:")).sort().join(",");
            if (!groups.has(sig)) groups.set(sig, new Set());
            for (const k of e) groups.get(sig).add(k);
        }
        return new Set([...groups.values()].map(enc));
    };
    const aliasOf = (e, q) => [...e].filter((k) => k.startsWith("a:" + q + "=")).map((k) => k.slice(k.indexOf("=") + 1));
    const forget = (e, q) => { for (const k of [...e]) if (k === "L:" + q || k === "N:" + q || k.startsWith("a:" + q + "=")) e.delete(k); };
    const events = (text, e) => {
        for (const x of text.matchAll(R(EVENT.source, "g"))) {
            const [, o1, o2, o3, maker, mp, call, local] = x;
            const p = o1 || o2 || o3;
            const rhs = p || local ? rhsOf(text, x.index + x[0].length) : "";
            const value = rhs;
            if (p) {
                const v = unwrap(rhs || "");
                if (ALLOC.test((rhs || "").trim()) || ALLOC.test(v)) {
                    if (!(/realloc/.test(v) && R("\\(\\s*(?:\\w+\\s*,\\s*)?\\*\\s*" + p + "\\b", "").test(v))) e.add("A:" + p);
                } else if (/^\w+$/.test(v) && e.has("L:" + v)) { e.add("A:" + p); e.add("a:" + v + "=" + p); }
                else if (/^\w+$/.test(v) && !/^(?:NULL|0)$/.test(v)) e.add("a:" + v + "=" + p);
            } else if (maker) e.add("A:" + mp);
            else if (call) {
                if (!OUT_FREES.test(call) && !freers.has(call)) continue;
                const open = x.index + x[0].length;
                for (const a of splitTopArgs(text.slice(open, closeParen(text, open) - 1))) {
                    const arg = unwrap(a).replace(/^&\s*/, "");
                    const m = lv.exec(arg);
                    if (m) e.delete("A:" + (m[1] || m[2] || m[3]));
                    else if (outs.includes(arg)) e.delete("A:" + arg);
                    else for (const q of aliasOf(e, arg)) e.delete("A:" + q);
                }
            } else if (local) {
                const v = (value || "").trim(), u = unwrap(v);
                forget(e, local);
                const m = lv.exec(u);
                const grown = R("realloc\\w*\\s*\\(\\s*(?:\\w+\\s*,\\s*)?\\*\\s*" + P + "\\b", "").exec(u);
                if (grown) e.add("a:" + local + "=" + grown[1]);
                else if (ALLOC.test(v) || ALLOC.test(u)) e.add("L:" + local);
                else if (m) e.add("a:" + local + "=" + (m[1] || m[2] || m[3]));
                else if (/^-\s*(?:\d*[1-9]\d*|[A-Z_]\w*)$|^[A-Z]\w*(?:ERR|FAIL|NOMEM|INVAL|OOM)\w*$/.test(u)) e.add("N:" + local);
            }
        }
        return e;
    };
    const drop = (e, name) => {
        e.delete("L:" + name);
        for (const p of aliasOf(e, name)) e.delete("A:" + p);
    };
    const refine = (e, atom, truth) => {
        let a = atom, t = truth, m;
        const maker = R("(?:posix_memalign|asprintf|vasprintf)\\s*\\(\\s*(?:\\([^()]*\\)\\s*)?" + P + "\\s*,", "").exec(a);
        if (maker) {
            const tail = a.slice(closeParen(a, a.indexOf("(", maker.index) + 1)).trim();
            const failedWhen = /^(?:==\s*0|>=\s*0|>\s*-\s*1|!=\s*-\s*1)/.test(tail) || /^!/.test(a) ? false : true;
            if (t === failedWhen) e.delete("A:" + maker[1]);
            return e;
        }
        if ((m = /^!\s*([\s\S]+)$/.exec(a))) { a = condAtom(m[1]); t = !t; }
        if ((m = /^([\s\S]+?)\s*(==|!=)\s*(?:NULL|0)$/.exec(a) || /^(?:NULL|0)\s*(==|!=)\s*([\s\S]+)$/.exec(a))) {
            const flip = /^(?:==|!=)$/.test(m[1]);
            a = condAtom(flip ? m[2] : m[1]);
            if ((flip ? m[1] : m[2]) === "==") t = !t;
        }
        const set = /^([^=<>!&|]+?(?:->[^=<>!&|]+?)*)\s*=(?!=)/.exec(a);
        if (set) a = condAtom(set[1].replace(/^(?:const\s+)?(?:\w+\s+)+\*+\s*(?=\w+$)/, ""));
        const o = lv.exec(a);
        if (o) { if (!t) e.delete("A:" + (o[1] || o[2] || o[3])); return e; }
        if (/^\w+$/.test(a)) {
            if (!t) { drop(e, a); e.delete("N:" + a); }
            else if (D47_STATUS.test(a)) e.add("N:" + a);
            return e;
        }
        if ((m = /^(\w+)\s*(<|>=)\s*0$/.exec(a)) && D47_STATUS.test(m[1])) {
            if (t === (m[2] === "<")) e.add("N:" + m[1]); else e.delete("N:" + m[1]);
        }
        return e;
    };
    const cond = (text, st) => {
        const c = condAtom(text);
        const ors = d47Split(c, "|"), ands = ors.length > 1 ? [] : d47Split(c, "&");
        const parts = ors.length > 1 ? ors : ands;
        return [true, false].map((truth) => {
            const out = new Set();
            const split = parts.length > 1 && (ors.length > 1) === truth;
            for (const s of st) {
                if (split) for (const part of parts) out.add(enc(refine(dec(s), part, truth)));
                else out.add(enc(parts.reduce((e, part) => refine(e, part, truth), dec(s))));
            }
            return cap(out);
        });
    };
    const hits = new Map();
    pathWalk(body, {
        start: [""], jumps: gotoTargets,
        stmt: (text, st) => cap(new Set([...st].map((s) => enc(events(text, dec(s)))))),
        cond,
        exit: (text, st, at) => {
            if (!text) return;
            for (const s of st) {
                const e = dec(s);
                if (!isError(text, e)) continue;
                for (const k of e) if (k.startsWith("A:") && !hits.has(at + k)) hits.set(at + k, [at, k.slice(2), text]);
            }
        },
    });
    return [...hits.values()];
}
check("D47-outparam-leak-on-error", "error", "*out = malloc(...) into an out-parameter, then an error return that does not free(*out): the caller sees the failure and never frees the buffer", (path, raw, blank, fns, out) => {
    let freers = null;
    for (const [, sig, , , , , body, off] of fns) {
        const outs = outparams(sig).filter((p) => /^\w+$/.test(p));
        if (!outs.length || !R("(?<![\\w.>])(?:" + OUT_ALLOCATORS + "|posix_memalign|asprintf|vasprintf)\\s*\\(", "").test(body)) continue;
        if (!freers) freers = fileFreers(blank, fns);
        const returns = [...body.matchAll(/\breturn\b\s*([^;]*);/g)].map((r) => unwrap(r[1] || ""));
        const last = returns[returns.length - 1];
        const zeroFails = /\b(?:bad|fail\w*|err\w*|oom)\s*:(?!:)[^}]*?\breturn\s+0\s*;/.test(body);
        const negative = returns.some((v) => /^-\s*(?:\d*[1-9]\d*|[A-Z_]\w*)$/.test(v));
        const isError = (text, e) => {
            const v = unwrap(text.replace(/^\s*return\b/, "").replace(/;\s*$/, ""));
            if (/^-\s*(?:\d*[1-9]\d*|[A-Z_]\w*)$|^(?:JS_EXCEPTION|NULL|false|FALSE)$/.test(v)) return true;
            if (/^[A-Z][A-Z0-9_]*$/.test(v)) return /ERR|FAIL|NOMEM|INVAL|OOM|_E_|^E[A-Z]+$/.test(v) && !/(?:^|_)(?:OK|SUCCESS|NOERR|NONE)(?:_|$)/.test(v);
            if (/^\d+$/.test(v)) return !negative && (v === "0" ? /^(?:1|true|TRUE)$/.test(last) || zeroFails : v === "1" && last === "0" && !zeroFails);
            return /^\w+$/.test(v) && e.has("N:" + v);
        };
        for (const [at, p, text] of d47Leaks(body, outs, freers, isError))
            out.push(new Defect("D47", "error", path, lineOf(blank, off + at),
                bodyRaw(raw, off + at, text),
                "*" + p + " was allocated here and this error return leaves it allocated -- free(*" + p + "); *" + p + " = NULL first"));
    }
});

const FALLIBLE_LOCK_PAIRS = [
    ["JS_LockArrayBuffer", "JS_UnlockArrayBuffer"],
    ["dyn_res_lock", "dyn_res_unlock"],
];

function fallibleLockPaths(body, lk, ul) {
    const isLk = new RegExp("\\b" + lk + "\\s*\\(", "g");
    const isUl = new RegExp("\\b" + ul + "\\s*\\(", "g");
    const lkCond = new RegExp("\\b" + lk + "\\s*\\(");
    const ulCond = new RegExp("\\b" + ul + "\\s*\\(");
    let leak = false;
    const step = (st, text) => {
        const nl = (text.match(isLk) || []).length;
        const nu = (text.match(isUl) || []).length;
        if (!nl && !nu) return st;
        return new Set([...st].map((x) => Math.max(0, Math.min(4, x + nl - nu))));
    };
    const overflow = pathWalk(body, {
        start: [0],
        stmt: (text, st) => step(st, text),
        cond: (text, st) => {
            if (!lkCond.test(text) || ulCond.test(text)) return [st, st];
            const nl = (text.match(isLk) || []).length;
            const failOnTrue = /<\s*0\b|!=\s*0\b/.test(text) || /^\s*!/.test(text);
            const eqZero = /==\s*0\b|>=\s*0\b/.test(text);
            const dec = new Set([...st].map((x) => Math.max(0, x - nl)));
            if (failOnTrue && !eqZero) return [dec, st];
            if (eqZero && !failOnTrue) return [st, dec];
            return [st, dec];
        },
        exit: (text, st) => {
            if ([...st].some((x) => x > 0)) leak = true;
        },
    });
    return leak || overflow;
}

check("D52-scoped-lock-balance", "error", "fallible engine RW-lock acquired without a matching unlock on every exit path", (path, raw, blank, fns, out) => {
    for (const [name, sig, l0, , , , body] of fns) {
        const params = new Set();
        const pi = sig.indexOf("(");
        if (pi >= 0) {
            for (const tok of sig.slice(pi + 1, sig.lastIndexOf(")")).split(",")) {
                const m = /([A-Za-z_]\w*)\s*(?:\[\s*\])?\s*$/.exec(tok.trim());
                if (m && tok.includes("*")) params.add(m[1]);
            }
        }
        for (const [lk, ul] of FALLIBLE_LOCK_PAIRS) {
            const nl = count("\\b" + lk + "\\s*\\(", body);
            const nu = count("\\b" + ul + "\\s*\\(", body);
            if (!nl) continue;
            // Ownership-transfer helpers acquire into a caller-owned pointer parameter or struct member (&in->lock) and return it unlocked.
            if (!nu) {
                const lm = new RegExp("\\b" + lk + "\\s*\\(([^;)]*)\\)").exec(body);
                if (lm) {
                    const lastArg = (splitTopArgs(lm[1]).pop() || "").trim().replace(/^&\s*/, "");
                    if (lastArg.includes("->") || params.has(lastArg)) continue;
                }
            }
            // Indexed lock arrays (&locks[i]) unlocked via a paired loop on every exit path: check that unlock covers every post-lock exit.
            const arrLk = new RegExp("\\b" + lk + "\\s*\\([^;)]*&\\s*([A-Za-z_]\\w*)\\s*\\[").exec(body);
            if (arrLk && new RegExp("\\b" + ul + "\\s*\\([^;)]*&\\s*" + reEsc(arrLk[1]) + "\\s*\\[").test(body)) {
                const after = body.slice(arrLk.index + arrLk[0].length);
                const ulRe = new RegExp("\\b" + ul + "\\s*\\([^;)]*&\\s*" + reEsc(arrLk[1]) + "\\s*\\[");
                let arrLeak = false;
                pathWalk("{" + after, {
                    start: [1],
                    stmt: (text, st) => (ulRe.test(text) ? new Set([0]) : st),
                    exit: (text, st) => { if ([...st].some((x) => x > 0)) arrLeak = true; },
                });
                if (!arrLeak) continue;
            }
            if (fallibleLockPaths(body, lk, ul)) {
                out.push(new Defect("D52", "error", path, l0, name + ": " + nl + " " + lk + " vs " + nu + " " + ul,
                    "a post-lock exit path leaves " + lk + " held permanently -- unlock on every exit path or cleanup label"));
            }
        }
    }
});

check("D53-offload-contract", "error", "DYN_OFFLOAD_* runs JS APIs/ctx on a worker thread or gates offloading with dyn_fiber_any() instead of dyn_fiber_can_offload()", (path, raw, blank, fns, out) => {
    const p = path.replaceAll("\\", "/");
    if (/(?:^|\/)dyna-nat\.h$/.test(p)) return;
    const fiberEntries = new Set();
    for (const m of blank.matchAll(/\bdyn_fiber_start\s*\([^,]+,\s*([A-Za-z_]\w*)\s*,/g))
        fiberEntries.add(m[1]);
    const offRe = /\bDYN_OFFLOAD_(?:CPU|IO)(_IF)?\s*\(/g;
    for (const [name, , , , , , body, off] of fns) {
        const hits = [...body.matchAll(offRe)];
        if (!hits.length) continue;
        for (const m of hits) {
            const open = m.index + m[0].length;
            const end = closeParen(body, open);
            const inner = body.slice(open, end - 1);
            const args = splitTopArgs(inner);
            const condExpr = m[1] ? (args[0] || "").trim() : "";
            const expr = (m[1] ? args.slice(1).join(",") : inner).trim();
            const jsCall = /\b(JS_[A-Z]\w*)\s*\(/.exec(expr);
            if (jsCall) {
                out.push(new Defect("D53", "error", path, lineOf(blank, off + m.index),
                    bodyRaw(raw, off + m.index, body.slice(m.index, Math.min(end, m.index + 80))),
                    name + ": " + jsCall[1] + "() called inside DYN_OFFLOAD_* runs on a worker thread without JS engine ownership"));
            } else if (!m[1] && /(?:^|[,(\s])ctx(?:[,)\s]|$)/.test(expr) && !/\bctx\s*->/.test(expr)) {
                out.push(new Defect("D53", "error", path, lineOf(blank, off + m.index),
                    bodyRaw(raw, off + m.index, body.slice(m.index, Math.min(end, m.index + 80))),
                    name + ": JSContext* ctx passed into unconditional DYN_OFFLOAD_* worker expression"));
            } else if (m[1] && /(?:^|[,(\s])ctx(?:[,)\s]|$)/.test(expr) && !/\bctx\s*->/.test(expr)
                && (!/^\w+$/.test(condExpr) || !R("\\b" + reEsc(condExpr) + "\\b", "").test(expr))) {
                out.push(new Defect("D53", "error", path, lineOf(blank, off + m.index),
                    bodyRaw(raw, off + m.index, body.slice(m.index, Math.min(end, m.index + 80))),
                    name + ": JSContext* ctx passed into DYN_OFFLOAD_*_IF without forwarding its live flag"));
            }
        }
        const anyM = /\bdyn_fiber_any\s*\(\s*\)/.exec(body);
        if (anyM && !fiberEntries.has(name) && !/\bdyn_fiber_can_offload_slow\s*\(/.test(body)) {
            out.push(new Defect("D53", "error", path, lineOf(blank, off + anyM.index),
                bodyRaw(raw, off + anyM.index, body.slice(anyM.index, anyM.index + 40)),
                name + ": use dyn_fiber_can_offload() instead of dyn_fiber_any() when gating DYN_OFFLOAD_*"));
        }
    }
});

check("D54-coercion-toctou", "warn", "ArrayBuffer/TypedArray invariant checked before a JS-invoking coercion and mutated afterwards without re-checking", (path, raw, blank, fns, out) => {
    const checkRe = /\b(?:abuf_is_detached|abuf->detached|ta_immutable|abuf->lock_write|abuf->lock_reads|JS_CheckWritableBuffer)\b/g;
    const coerceRe = /\b(JS_To(?:Int\w*|Uint\w*|Float\w*|BigInt\w*|Index|String|CString\w*)|JS_GetProperty\w*|JS_Call\w*|JS_Invoke\w*)\s*\(/g;
    const mutRe = /\b(?:JS_DetachArrayBuffer|js_realloc\w*\s*\([^;]*abuf->data|memcpy\s*\(\s*(?:ptr|dst|p->u\.array|abuf->data)|memmove\s*\(\s*(?:ptr|dst|p->u\.array|abuf->data)|memset\s*\(\s*(?:ptr|dst|p->u\.array|abuf->data)|put_u(?:16|32|64)\s*\(\s*ptr)/;
    const recheckRe = /\b(?:abuf_is_detached|abuf->detached|ta_immutable|abuf->lock_write|abuf->lock_reads|JS_CheckWritableBuffer|validate_typed_array|get_typed_array_buf|JS_IsArrayBufferDetached)\b/;
    for (const [name, , , , , , body, off] of fns) {
        if (!checkRe.test(body)) continue;
        checkRe.lastIndex = 0;
        const firstCheck = checkRe.exec(body);
        if (!firstCheck) continue;
        const mutM = mutRe.exec(body.slice(firstCheck.index));
        if (!mutM) continue;
        const mutAt = firstCheck.index + mutM.index;
        const between = body.slice(firstCheck.index, mutAt);
        const coercions = [...between.matchAll(coerceRe)];
        if (!coercions.length) continue;
        const lastCoerce = coercions[coercions.length - 1];
        const afterCoerce = between.slice(lastCoerce.index + lastCoerce[0].length);
        if (recheckRe.test(afterCoerce)) continue;
        out.push(new Defect("D54", "warn", path, lineOf(blank, off + firstCheck.index + lastCoerce.index),
            bodyRaw(raw, off + firstCheck.index + lastCoerce.index, body.slice(firstCheck.index + lastCoerce.index, firstCheck.index + lastCoerce.index + 60)),
            name + ": " + lastCoerce[1] + "() can run user JS (valueOf/getter) and lock or detach the ArrayBuffer -- re-check buffer state after coercion"));
    }
});

check("D55-void-or-closing-throws", "error", "void non-error callback calls throwing lookup (dyn_res_native/JS_GetOpaque2) or DynResource closing hook aborts early before teardown", (path, raw, blank, fns, out) => {
    const closings = new Set();
    for (const m of blank.matchAll(/\bdyn_res_set_closing\s*\([^,]+,\s*([A-Za-z_]\w*)\s*\)|\.\s*closing\s*=\s*([A-Za-z_]\w*)\b|->\s*closing\s*=\s*([A-Za-z_]\w*)\b/g)) {
        const fn = m[1] || m[2] || m[3];
        if (fn && fn !== "NULL") closings.add(fn);
    }
    for (const [name, sig, , , , , body, off] of fns) {
        if (closings.has(name)) {
            const th = /\breturn\s+(?:JS_EXCEPTION\b|JS_Throw\w*\s*\()/.exec(body);
            if (th && /\b(?:poisoned|closed|JS_DetachArrayBuffer|JS_FreeValue|free\s*\()/.test(body.slice(th.index + th[0].length))) {
                out.push(new Defect("D55", "error", path, lineOf(blank, off + th.index),
                    bodyRaw(raw, off + th.index, body.slice(th.index, th.index + 60)),
                    name + ": DynResource closing hook returns an exception before completing teardown (dyn_res_close_method releases unconditionally)"));
            }
        }
        const retVoid = /^(?:(?:static|inline|force_inline|no_inline)\s+)*void\s+\*?\s*/.exec(sig.trim());
        if (retVoid && !retVoid[0].includes("*") && !/throw|fail|err|reject|raise|report/i.test(name)) {
            const lk = /\b(dyn_res_native|JS_GetOpaque2)\s*\(/.exec(body);
            if (lk && !/\b(?:JS_GetException|dyn_exc_drop)\s*\(/.test(body)) {
                out.push(new Defect("D55", "error", path, lineOf(blank, off + lk.index),
                    bodyRaw(raw, off + lk.index, body.slice(lk.index, lk.index + 60)),
                    name + ": void callback calls throwing " + lk[1] + "() -- use non-throwing dyn_res_peek()/JS_GetOpaque() to avoid dangling exceptions"));
            }
        }
    }
});

function jsonPy(v, ind, depth) {
    const pad = "\n" + " ".repeat(ind * (depth + 1)), end = "\n" + " ".repeat(ind * depth);
    if (Array.isArray(v)) return v.length ? "[" + pad + v.map((x) => jsonPy(x, ind, depth + 1)).join("," + pad) + end + "]" : "[]";
    if (v && typeof v === "object") {
        const ks = Object.keys(v).sort(cmpStr);
        return ks.length ? "{" + pad + ks.map((k) => jsonPy(k, ind, depth + 1) + ": " + jsonPy(v[k], ind, depth + 1)).join("," + pad) + end + "}" : "{}";
    }
    if (typeof v === "string") return JSON.stringify(v).replace(/[\u007f-￿]/g, (c) => "\\u" + c.charCodeAt(0).toString(16).padStart(4, "0"));
    return JSON.stringify(v);
}

const SEV_ORDER = { error: 0, warn: 1, info: 2 };

const SUPPRESS_FILE = "tools/defects-baseline.tsv";
const SUPPRESS_HEAD = "file\trule\tfunction\tcount\treason";

function relKey(root, p) {
    return p.startsWith(root + "/") ? p.slice(root.length + 1) : p;
}

export function parseSuppressions(text) {
    const rows = [];
    const seen = new Set();
    const lines = text.split("\n");
    if (lines[0] !== SUPPRESS_HEAD) throw new Error("line 1 must be the header '" + SUPPRESS_HEAD.replaceAll("\t", "<TAB>") + "'");
    for (let i = 1; i < lines.length; i++) {
        const l = lines[i];
        if (l === "") continue;
        const f = l.split("\t");
        if (f.length !== 5) throw new Error("line " + (i + 1) + ": want 5 tab-separated fields, got " + f.length);
        const [file, rule, fn, cnt, reason] = f;
        const count = Number(cnt);
        if (!/^D\d\d$/.test(rule)) throw new Error("line " + (i + 1) + ": rule '" + rule + "' is not Dnn");
        if (!file || !fn || !Number.isInteger(count) || count < 1) throw new Error("line " + (i + 1) + ": empty file/function or count < 1");
        if (pyStrip(reason).length < 8) throw new Error("line " + (i + 1) + ": a reason of at least 8 characters is required");
        const k = file + "\t" + rule + "\t" + fn;
        if (seen.has(k)) throw new Error("line " + (i + 1) + ": duplicate row for " + k.replaceAll("\t", " "));
        seen.add(k);
        rows.push({ file, rule, fn, count, reason, found: 0 });
    }
    return rows;
}

export function applySuppressions(root, all, rows) {
    const byKey = new Map(rows.map((r) => [r.file + "\t" + r.rule + "\t" + r.fn, r]));
    const groups = new Map();
    for (const d of all) {
        const k = relKey(root, d.file) + "\t" + d.check + "\t" + d.fn;
        if (!byKey.has(k)) continue;
        if (!groups.has(k)) groups.set(k, []);
        groups.get(k).push(d);
    }
    const suppressed = [];
    for (const [k, ds] of groups) {
        const r = byKey.get(k);
        r.found = ds.length;
        if (ds.length > r.count) continue;
        for (const d of ds) {
            d.suppressed = true;
            suppressed.push(d);
        }
    }
    const stale = rows.filter((r) => r.found < r.count);
    return { rows, stale, suppressed };
}

export function runDefects(rootArg, args, o) {
    const root = abspath(rootArg);
    SCAN_ROOT = root;
    NO_GIT = !!args.noGit;
    if (!isdir(root)) {
        writeErr("defect scanner: not a directory: " + root + "\n");
        return 2;
    }
    const files = [...scanFiles(root)];
    PROJECT_JUMPS = new Set();
    PROJECT_GOTOS = new Map();
    for (const p of files) {
        if (!/\.(?:h|inc|inc\.c)$/.test(p) || !statOk(p)) continue;
        try {
            const text = readText(p, "utf8-replace");
            if (text.includes("#define") && text.length <= MAX_FILE) {
                const blank = blankC(text);
                jumpMacros(blank, PROJECT_JUMPS);
                gotoMacros(blank, PROJECT_GOTOS);
            }
        } catch (e) {
            continue;
        }
    }
    const live = new Map();
    for (const p of files) {
        live.set(p, statOk(p) ? fileDefects(p) : [[], [unscanned(p, 0, "unreadable file")]]);
    }
    const all = [];
    const includesOf = new Map();
    const incs = [];
    for (const p of files) {
        const res = live.get(p);
        if (res === undefined) continue;
        const [inc, out] = res;
        includesOf.set(p, inc);
        if (p.endsWith(".inc.c") || p.endsWith(".inc")) incs.push(p);
        for (const d of out) all.push(d);
    }
    projectChecks(root, all, includesOf, incs);
    for (const d of all) if (!d.fn) d.fn = "-";

    const supPath = args.noSuppress ? null : (args.suppress || join(root, SUPPRESS_FILE));
    let sup = { rows: [], stale: [], suppressed: [] };
    if (supPath && (args.suppress || exists(supPath))) {
        try {
            sup = applySuppressions(root, all, parseSuppressions(readText(supPath)));
        } catch (ex) {
            writeErr("defect scanner: bad suppression file " + supPath + ": " + (ex.message || String(ex)) + "\n");
            return 2;
        }
    }
    const shown = all.filter((d) => !d.suppressed);
    const supBy = new Map();
    for (const d of sup.suppressed) supBy.set(d.check, (supBy.get(d.check) || 0) + 1);

    const stats = new Map();
    const bySev = new Map();
    shown.sort((a, b) => (SEV_ORDER[a.sev] - SEV_ORDER[b.sev]) || cmpStr(a.check, b.check) || cmpStr(a.file, b.file) || (a.line - b.line));
    for (const d of shown) {
        stats.set(d.check, (stats.get(d.check) || 0) + 1);
        if (!bySev.has(d.check)) bySev.set(d.check, { error: 0, warn: 0, info: 0 });
        bySev.get(d.check)[d.sev]++;
    }
    let ne = 0, nw = 0, ni = 0;
    for (const d of shown) {
        if (d.sev === "error") ne++;
        else if (d.sev === "warn") nw++;
        else if (d.sev === "info") ni++;
    }
    o.print("defect scanner: " + shown.length + " findings (" + ne + " error, " + nw + " warn, " + ni + " info); " +
        sup.suppressed.length + " baselined, " + sup.stale.length + " stale baseline rows");
    for (const [cid, , title] of DEFECT_META) {
        const id = cid.split("-")[0];
        const n = stats.get(id) || 0, nb = supBy.get(id) || 0;
        if (!n && !nb) continue;
        const s = bySev.get(id) || { error: 0, warn: 0, info: 0 };
        const split = ["error", "warn", "info"].filter((k) => s[k]).map((k) => k + " " + s[k]).join(" ") || "none 0";
        o.print("  " + cid.padEnd(34) + " " + split.padEnd(18) + " " + ("+" + nb + " baselined").padEnd(14) + "  " + title);
    }
    for (const [cid] of DEFECT_META) {
        const id = cid.split("-")[0], st = STAGES.get(id), ss = STAGE_STATS.get(id);
        if (!st || !ss) continue;
        o.print("  stages " + id + ": raw " + ss.raw + st.map((x, i) => " -> " + x[0] + " " + ss.after[i]).join("") + " -> final " + ss.after[st.length - 1]);
    }
    let gateFail = 0;
    if (args.gate) {
        const gated = new Set(args.gate.split(",").map((x) => x.trim()).filter(Boolean));
        for (const d of shown) if (gated.has(d.check) && d.sev !== "info") { o.print("GATE " + d.fmt(root)); gateFail++; }
        for (const r of sup.stale) { o.print("GATE stale row " + r.file + " " + r.rule + " " + r.fn + ": " + r.count + " baselined, " + r.found + " found -- lower the count"); gateFail++; }
    }
    if (args.baselineRef && supPath) {
        let refText = null;
        if (args.baselineRef.startsWith("file:")) refText = exists(args.baselineRef.slice(5)) ? readText(args.baselineRef.slice(5)) : null;
        else refText = gitShow(root, args.baselineRef + ":" + SUPPRESS_FILE);
        if (refText !== null) {
            let ref;
            try {
                ref = parseSuppressions(refText);
            } catch (ex) {
                ref = [];
            }
            const refBy = new Map(ref.map((r) => [r.file + "\t" + r.rule + "\t" + r.fn, r.count]));
            const refRules = new Set(ref.map((r) => r.rule));
            for (const r of sup.rows) {
                const was = refBy.get(r.file + "\t" + r.rule + "\t" + r.fn);
                if (was === undefined ? refRules.has(r.rule) : r.count > was) {
                    o.print("GATE baseline grew vs " + args.baselineRef + ": " + r.file + " " + r.rule + " " + r.fn + " " + (was === undefined ? "new row" : was + " -> " + r.count));
                    gateFail++;
                }
            }
        }
    }
    if (gateFail) o.print("gate: " + gateFail + " finding(s) outside the shrink-only baseline");
    const show = sys.getEnv("DEFECT_VERBOSE") || (args.defectsAll ? "1" : "");
    for (const d of shown) if (show === "1" || show === "all" || d.sev === "error") o.print(d.fmt(root));
    for (const r of sup.stale) o.print("STALE " + r.file + "\t" + r.rule + "\t" + r.fn + "\t" + r.count + " baselined, " + r.found + " found: shrink the row");
    if (args.emitTsv) {
        const groups = new Map();
        for (const d of shown) {
            const k = relKey(root, d.file) + "\t" + d.check + "\t" + d.fn;
            groups.set(k, (groups.get(k) || 0) + 1);
        }
        for (const k of [...groups.keys()].sort(cmpStr)) o.print("TSV\t" + k + "\t" + groups.get(k) + "\t");
    }

    if (args.updateBaseline) {
        const keys = [...new Set(shown.map((d) => d.key()))].sort(cmpStr);
        const counts = {};
        for (const [k, n] of stats) counts[k] = n;
        file_.writeFile(args.updateBaseline, jsonPy({ keys, counts }, 1, 0));
        o.print("baseline written: " + keys.length + " keys -> " + args.updateBaseline);
        return 0;
    }
    const bl = args.defectsBaseline;
    if (bl && exists(bl)) {
        let base;
        try {
            base = new Set(JSON.parse(readText(bl)).keys || []);
        } catch (ex) {
            writeErr("defect scanner: unreadable baseline " + bl + ": " + String(ex) + "\n");
            return 2;
        }
        const neu = shown.filter((d) => !base.has(d.key()));
        for (const d of neu) o.print("NEW " + d.fmt(root));
        o.print("baseline: " + base.size + " known, " + neu.length + " new");
        if (neu.length) return 1;
    }
    return ne || gateFail ? 1 : 0;
}

function gitShow(root, spec) {
    const g = sys.exec("git", ["-C", root, "show", spec], { maxBuffer: 1 << 30 });
    return g.code === 0 ? String(g.stdout) + String(g.stderr) : null;
}

function parseArgs(argv) {
    const a = { root: ".", defectsBaseline: null, updateBaseline: null, defectsAll: false, jobs: 0, suppress: null, noSuppress: false, emitTsv: false, gate: null, baselineRef: null };
    let gotRoot = false;
    for (let i = 0; i < argv.length; i++) {
        const t = argv[i];
        const take = () => {
            if (i + 1 >= argv.length) throw new Error("argument " + t + ": expected one argument");
            return argv[++i];
        };
        if (t === "--defects") continue;
        else if (t === "--defects-all") a.defectsAll = true;
        else if (t === "--defects-baseline") a.defectsBaseline = take();
        else if (t.startsWith("--defects-baseline=")) a.defectsBaseline = t.slice(19);
        else if (t === "--update-baseline") a.updateBaseline = take();
        else if (t.startsWith("--update-baseline=")) a.updateBaseline = t.slice(18);
        else if (t === "--jobs") a.jobs = parseInt(take(), 10);
        else if (t === "--suppress") a.suppress = take();
        else if (t === "--no-suppress") a.noSuppress = true;
        else if (t === "--emit-tsv") a.emitTsv = true;
        else if (t === "--no-git") a.noGit = true;
        else if (t === "--gate") a.gate = take();
        else if (t === "--baseline-ref") a.baselineRef = take();
        else if (t.startsWith("-") && t !== "-") throw new Error("unrecognized arguments: " + t);
        else if (!gotRoot) {
            a.root = t;
            gotRoot = true;
        } else throw new Error("unrecognized arguments: " + t);
    }
    return a;
}

let args;
try {
    args = parseArgs(scriptArgs.slice(1));
} catch (e) {
    writeErr("usage: defects.js [-h] [--defects-baseline PATH] [--update-baseline PATH] [--defects-all] [--jobs N] [--suppress TSV] [--no-suppress] [--emit-tsv] [--gate RULES] [--baseline-ref REF] [--no-git] [root]\ndefects.js: error: " + e.message + "\n");
    sys.exit(2);
}
const o = new (await import("./pyshim.js")).Out();
const rc = runDefects(args.root, args, o);
o.flush();
sys.exit(rc);
