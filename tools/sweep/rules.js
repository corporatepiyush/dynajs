// library: imported by tools/sweep.js
// Per-file and per-function static analysis rules.
import { MultiMatcher } from "dyna:matcher";
import {
    WORD_STR,
    isWordCode,
    iw,
    inSet,
    pc,
    ch,
    wb,
    we,
    trim,
    ereEsc,
    u16len,
    win,
    normSnip,
    scan,
    linesOf,
    lineAt,
    mask,
    closeParen,
    braceEnd,
    parenEnd,
    splitFns,
} from "./lib.js";

// Compiled path globs keyed by meta.dat column 8/9 strings.
// Self-exemptions cover sweep .js and .dat sources.
export const GL = {
    "^src/.*\\.[ch]$": /^src\/.*\.[ch]$/,
    "^src/fuzz/": /^src\/fuzz\//,
    "^src/modules/libc/libc-event-loop\\.c$": /^src\/modules\/libc\/libc-event-loop\.c$/,
    "^src/(modules/[^/]+|types)/[^/]+\\.d\\.ts$": /^src\/(modules\/[^/]+|types)\/[^/]+\.d\.ts$/,
    "^tests/.*\\.(js|mjs)$": /^tests\/.*\.(js|mjs)$/,
    "^tests/agent/": /^tests\/agent\//,
    "^tests/.*\\.(js|mjs|sh)$": /^tests\/.*\.(js|mjs|sh)$/,
    "^tests/lib/services\\.js$|^tests/agent/": /^tests\/lib\/services\.js$|^tests\/agent\//,
    "^\\.agent-work/.*\\.(sh|bash)$": /^\.agent-work\/.*\.(sh|bash)$/,
    "/(export|orig|[^/]*\\.bak|base|cutbase[^/]*|keep[^/]*|rec-[^/]*|dry[^/]*|b2)/": /\/(export|orig|[^/]*\.bak|base|cutbase[^/]*|keep[^/]*|rec-[^/]*|dry[^/]*|b2)\//,
    "^tests/.*\\.js$": /^tests\/.*\.js$/,
    "^tests/lib/services\\.js$": /^tests\/lib\/services\.js$/,
    "^tests/(lib/dyn-isweep\\.h|.*_isweep\\.c)$": /^tests\/(lib\/dyn-isweep\.h|.*_isweep\.c)$/,
    "(\\.(sh|bash)$|^(src|tests|tools|bench|examples)/.*\\.(c|h|js|mjs|cjs)$)": /(\.(sh|bash)$|^(src|tests|tools|bench|examples)\/.*\.(c|h|js|mjs|cjs)$)/,
    "^tools/(sweep\\.js|sweep/[a-z-]+\\.(js|dat))$|^tests/agent/": /^tools\/(sweep\.js|sweep\/[a-z-]+\.(js|dat))$|^tests\/agent\//,
    "^\\.agent-work/(manual-run/)?[^/]+\\.(sh|bash)$": /^\.agent-work\/(manual-run\/)?[^/]+\.(sh|bash)$/,
    "\\.(sh|bash)$": /\.(sh|bash)$/,
    "(^|/)(docker|android)/|^tests/ctest/linux|Dockerfile": /(^|\/)(docker|android)\/|^tests\/ctest\/linux|Dockerfile/,
    "(\\.(sh|bash)$|^tools/.*\\.(js|mjs)$|^tests/.*\\.(js|mjs)$)": /(\.(sh|bash)$|^tools\/.*\.(js|mjs)$|^tests\/.*\.(js|mjs)$)/,
    "^tools/(sweep\\.js|sweep/[a-z-]+\\.(js|dat))$|(^|/)(docker|android)/|Dockerfile": /^tools\/(sweep\.js|sweep\/[a-z-]+\.(js|dat))$|(^|\/)(docker|android)\/|Dockerfile/,
    "\\.(sh|bash|js|mjs)$": /\.(sh|bash|js|mjs)$/,
    "^tools/(sweep\\.js|sweep/[a-z-]+\\.(js|dat))$": /^tools\/(sweep\.js|sweep\/[a-z-]+\.(js|dat))$/,
    "^tools/(.*\\.(js|mjs)|agent/.*\\.(sh|bash))$": /^tools\/(.*\.(js|mjs)|agent\/.*\.(sh|bash))$/,
    "/wait-for\\.sh$": /\/wait-for\.sh$/,
    "^(src|tools|tests|examples|bench)/|^README\\.md$|^build\\.sh$|\\.d\\.ts$": /^(src|tools|tests|examples|bench)\/|^README\.md$|^build\.sh$|\.d\.ts$/,
    "^src/(core/ds|modules/structures)/.*\\.[ch]$": /^src\/(core\/ds|modules\/structures)\/.*\.[ch]$/,
    "^(tests|tools)/.*\\.(sh|bash|tsv)$": /^(tests|tools)\/.*\.(sh|bash|tsv)$/,
    "^(src|tests|tools|examples|bench|docker)/.*\\.(c|h|js|mjs|ts|sh|bash|tsv|json|toml|ya?ml|txt|py)$|^[^/]+\\.(sh|js|ts|c|h)$": /^(src|tests|tools|examples|bench|docker)\/.*\.(c|h|js|mjs|ts|sh|bash|tsv|json|toml|ya?ml|txt|py)$|^[^/]+\.(sh|js|ts|c|h)$/,
};

// MultiMatcher prefilters for multi-needle rules (native C Aho-Corasick).
const SLASH_TMP = "/t" + "mp";
const PY_WORD = "py" + "thon";
export const PREFILTER_KEYS = {
    A02: ["printf", "JS_Throw"],
    A13: [
        "localtime", "gmtime", "ctime", "asctime", "getpw", "getgr",
        "gethost", "inet_ntoa", "ttyname", "getlogin", "strtok", "strerror",
    ],
    A15: ["JS_"],
    A25: ["xxh", "XXH", "hash64", "hash32", "wyhash", "siphash", "murmur", "fnv", "FNV", "_seeded"],
    E04: ["setTimeout", "sleep", "delay", "wait"],
    E05: ["listen", "bind", "serve", "Server", "port", "127.0.0.1:", "localhost:"],
    F03: ["seq"],
    F04: ["head"],
    F05: ["sed"],
    F06: [SLASH_TMP],
    F07: [PY_WORD, "pip"],
    F10: ["grep"],
    F11: ["date"],
    F12: ["stat"],
    F13: ["find"],
    F14: ["nproc"],
    F15: ["timeout"],
    F18: ["=======", "<<<<<<<", ">>>>>>>"],
    F19: ["writeFile", "appendFile", "makeDir", "mkdir", "link", "rename", "copyFile"],
    F21: ["55432", "56379"],
    F25: ["fork"],
};
const MM_PREFILTER = {};
const SINGLE_PREFILTER = {};
for (const k of Object.keys(PREFILTER_KEYS)) {
    const arr = PREFILTER_KEYS[k];
    if (arr.length === 1) SINGLE_PREFILTER[k] = arr[0];
    else MM_PREFILTER[k] = new MultiMatcher(arr);
}

export function prefilter(id, raw) {
    const s = SINGLE_PREFILTER[id];
    if (s !== undefined) return raw.indexOf(s) !== -1;
    const mm = MM_PREFILTER[id];
    if (mm) return mm.test(raw);
    return true;
}

// Per-file mutable context reused across files in a worker.
export const fctx = {
    path: "",
    raw: "",
    isC: false,
    isSh: false,
    code: "",
    haveC: false,
    rl: null,
    cl: null,
    fns: null,
    heredocs: null,
    cvInfo: null,
    curRule: 0,
    findings: [],
};

const RE_IS_C = /\.[ch]$/;
const RE_IS_SH = /\.(sh|bash)$/;

export function fileSet(path, raw) {
    fctx.path = path;
    fctx.raw = raw;
    fctx.isC = RE_IS_C.test(path);
    fctx.isSh = RE_IS_SH.test(path);
    fctx.haveC = false;
    fctx.code = "";
    fctx.rl = null;
    fctx.cl = null;
    fctx.fns = null;
    fctx.heredocs = null;
    fctx.cvInfo = null;
}

export function clearFindings() {
    fctx.findings.length = 0;
}

function needCode() {
    if (!fctx.haveC) {
        fctx.code = fctx.isC ? mask(fctx.raw, 1) : fctx.raw;
        fctx.haveC = true;
    }
    return fctx.code;
}

function needRL() {
    if (!fctx.rl) fctx.rl = linesOf(fctx.raw);
    return fctx.rl;
}

function needCL() {
    if (!fctx.cl) fctx.cl = linesOf(needCode());
    return fctx.cl;
}

function needFns() {
    if (!fctx.fns) {
        const c = needCode();
        fctx.fns = fctx.isC ? splitFns(c) : [];
    }
    return fctx.fns;
}

function rline(off) {
    return lineAt(needRL().starts, off);
}

function cline(off) {
    return lineAt(needCL().starts, off);
}

function rtext(ln) {
    const rl = needRL();
    return ln >= 1 && ln <= rl.n ? rl.lines[ln - 1] : "";
}

function pushFinding(ln, snip) {
    fctx.findings.push({
        rule: fctx.curRule,
        line: ln,
        snip: normSnip(snip),
    });
}

function hitC(off) {
    const ln = cline(off);
    pushFinding(ln, rtext(ln));
}

function hitR(off) {
    const ln = rline(off);
    pushFinding(ln, rtext(ln));
}

function hitFn(off, note) {
    const ln = cline(off);
    pushFinding(ln, note ? `${trim(rtext(ln))}  [${note}]` : rtext(ln));
}

function fnAt(idx) {
    const fns = needFns();
    let lo = 0;
    let hi = fns.length - 1;
    let best = -1;
    while (lo <= hi) {
        const m = (lo + hi) >> 1;
        if (fns[m].open <= idx) {
            best = m;
            lo = m + 1;
        } else {
            hi = m - 1;
        }
    }
    return best >= 0 && idx <= fns[best].close ? fns[best] : null;
}

function fnBody(f) {
    return fctx.code.slice(f.open, f.close + 1);
}

function fnScope(idx) {
    const f = fnAt(idx);
    return f ? fnBody(f) : fctx.code;
}

function lbHits(s, re, set) {
    const { pos, match, n } = scan(s, re);
    const hp = [];
    const hm = [];
    for (let i = 0; i < n; i++) {
        if (inSet(pc(s, pos[i]), set)) continue;
        hp.push(pos[i]);
        hm.push(match[i]);
    }
    return { hp, hm, n: hp.length };
}

function lbFirst(s, re, set) {
    re.lastIndex = 0;
    let m;
    while ((m = re.exec(s)) !== null) {
        if (!inSet(pc(s, m.index), set)) return m.index;
        if (m[0].length === 0) re.lastIndex++;
    }
    return -1;
}

function simpleC(re, set) {
    const C = needCode();
    const { hp, n } = lbHits(C, re, set);
    for (let i = 0; i < n; i++) hitC(hp[i]);
}

export function usesVar(s, v, set, noderef) {
    let off = 0;
    const vl = v.length;
    while (true) {
        const p = s.indexOf(v, off);
        if (p === -1) return false;
        off = p + 1;
        const e = p + vl;
        if (inSet(pc(s, p), set) || iw(ch(s, e))) continue;
        if (noderef && /^\s*(->|\.)/.test(s.slice(e, e + 200))) continue;
        return true;
    }
}

// ---- Precompiled rule regexes ----
const RE_A01_ALLOCA = /(__builtin_)?alloca\s*\(/g;
const RE_A01_DEFINE = /^\s*#\s*define($|[^A-Za-z0-9_])/;
const RE_A01_VLA_BRACKET = /\[\s*[a-z_][a-z0-9_]*\s*\]\s*[;=]/g;
const A01_TYPES = new Set([
    "char", "short", "int", "long", "float", "double", "size_t",
    "int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "uint32_t", "int64_t", "uint64_t",
]);
const RE_A01_AGG = /(struct|union)(\s+[A-Za-z_][A-Za-z0-9_]*)?\s*$/;

function isWsCode(c) {
    return c === 32 || c === 9 || c === 10 || c === 13 || c === 12 || c === 11;
}

function inAggregate(C, p) {
    let d = 0;
    for (let i = p - 1; i >= 0; i--) {
        const c = C.charCodeAt(i);
        if (c === 125) d++; // '}'
        else if (c === 123) { // '{'
            if (d) { d--; continue; }
            const head = C.slice(Math.max(0, i - 120), i);
            return RE_A01_AGG.test(head);
        }
    }
    return true;
}

function r_A01() {
    const C = needCode();
    if (C.indexOf("alloca") !== -1) {
        const { hp, n } = lbHits(C, RE_A01_ALLOCA, WORD_STR + ".>");
        for (let i = 0; i < n; i++) {
            const ln = cline(hp[i]);
            if (!RE_A01_DEFINE.test(rtext(ln))) hitC(hp[i]);
        }
    }
    if (C.indexOf("[") !== -1) {
        RE_A01_VLA_BRACKET.lastIndex = 0;
        let m;
        while ((m = RE_A01_VLA_BRACKET.exec(C)) !== null) {
            let k = m.index - 1;
            while (k >= 0 && isWsCode(C.charCodeAt(k))) k--;
            const vEnd = k + 1;
            while (k >= 0 && isWordCode(C.charCodeAt(k))) k--;
            const vStart = k + 1;
            if (vStart >= vEnd) continue;
            const vc0 = C.charCodeAt(vStart);
            if (vc0 >= 48 && vc0 <= 57) continue; // var cannot start with digit
            if (k < 0 || !isWsCode(C.charCodeAt(k))) continue;
            while (k >= 0 && isWsCode(C.charCodeAt(k))) k--;
            const tEnd = k + 1;
            while (k >= 0 && isWordCode(C.charCodeAt(k))) k--;
            const tStart = k + 1;
            if (!A01_TYPES.has(C.slice(tStart, tEnd))) continue;
            let declStart = tStart;
            let k2 = tStart - 1;
            if (k2 >= 0 && isWsCode(C.charCodeAt(k2))) {
                while (k2 >= 0 && isWsCode(C.charCodeAt(k2))) k2--;
                const wEnd = k2 + 1;
                while (k2 >= 0 && isWordCode(C.charCodeAt(k2))) k2--;
                const wStart = k2 + 1;
                const w = C.slice(wStart, wEnd);
                if (w === "unsigned" || w === "signed") {
                    declStart = wStart;
                    k2 = wStart - 1;
                    if (k2 >= 0 && isWsCode(C.charCodeAt(k2))) {
                        while (k2 >= 0 && isWsCode(C.charCodeAt(k2))) k2--;
                        const cEnd = k2 + 1;
                        while (k2 >= 0 && isWordCode(C.charCodeAt(k2))) k2--;
                        const cStart = k2 + 1;
                        if (C.slice(cStart, cEnd) === "const") declStart = cStart;
                    }
                } else if (w === "const") {
                    declStart = wStart;
                }
            }
            let sep = declStart - 1;
            while (sep >= 0 && isWsCode(C.charCodeAt(sep))) sep--;
            if (sep >= 0 && (C.charCodeAt(sep) === 59 || C.charCodeAt(sep) === 123)) {
                if (!inAggregate(C, declStart)) hitC(declStart);
            }
        }
    }
}

const RE_A02_CALL = /(printf|JS_Throw[A-Za-z0-9_]*)\s*\(/g;
const RE_A02_FMT = /%(l?[diu])/;
const RE_A02_TAIL = /,\s*(strlen|sizeof)\s*\(?[A-Za-z0-9_.>\s-]*\)?\s*\)\s*;$/;

function r_A02() {
    const R = fctx.raw;
    const { pos, match, n } = scan(R, RE_A02_CALL);
    let last = -1;
    for (let i = 0; i < n; i++) {
        let p = pos[i];
        const he = p + match[i].length;
        let s0 = p;
        while (s0 > 0 && isWordCode(R.charCodeAt(s0 - 1))) s0--;
        if (match[i].startsWith("printf")) {
            const name = R.slice(s0, p);
            if (name !== "" && name !== "s" && name !== "n" && name !== "sn" && name !== "f" && name !== "d") continue;
            p = s0;
        } else if (s0 !== p) {
            continue;
        }
        if (p <= last) continue;
        let semi = R.indexOf(";", he);
        if (semi === -1) semi = R.length;
        for (let q = he; q < semi; ) {
            const q1 = R.indexOf('"', q);
            if (q1 === -1 || q1 >= semi) break;
            const q2 = R.indexOf('"', q1 + 1);
            if (q2 === -1) break;
            const s = R.slice(q1 + 1, q2);
            if (RE_A02_FMT.test(s)) {
                const e = R.indexOf(";", q2 + 1);
                if (e !== -1) {
                    const tail = R.slice(q2 + 1, e + 1);
                    if (RE_A02_TAIL.test(tail)) {
                        hitR(p);
                        last = e;
                        break;
                    }
                }
            }
            q = q1 + 1;
        }
    }
}

const RE_A03_RHS = /=\s*(strlen|strnlen|read|write|recv|send|recvfrom|sendto|pread|pwrite|ftell|lseek|ftello)\s*\(/g;
const RE_A03_PRE = /(int|unsigned(\s+int)?|int32_t|uint32_t|short|uint16_t)\s+[A-Za-z0-9_]+\s*$/;

function r_A03() {
    const C = needCode();
    const { pos, n } = scan(C, RE_A03_RHS);
    for (let i = 0; i < n; i++) {
        const j = Math.max(0, pos[i] - 240);
        const pre = C.slice(j, pos[i]);
        const m = RE_A03_PRE.exec(pre);
        if (!m) continue;
        const p = j + m.index;
        if (p > 0 && isWordCode(C.charCodeAt(p - 1))) continue;
        hitC(p);
    }
}

const RE_A07 = /#[ \t]*if[ \t]+0/g;

function r_A07() {
    const C = needCode();
    const { pos, match, n } = scan(C, RE_A07);
    for (let i = 0; i < n; i++) {
        const end = pos[i] + match[i].length;
        if (iw(ch(C, end))) continue;
        let p = pos[i] - 1;
        while (p >= 0 && (C[p] === " " || C[p] === "\t")) p--;
        if (p < 0 || C[p] === "\n") hitC(p + 1);
    }
}

const RE_A09_CALL = /(^|[^A-Za-z0-9_.>])(close|fclose|write|send|unlink|free|fsync|pthread_[a-z_]*(lock|create|join|init|destroy))\s*\(/;
const RE_A09_COMP = /(<<|>>|[-+*/%&|^])=($|[^=])/;
const RE_A09_CMP = /(<|>)=/;
const RE_A09_ASSERT = /assert\s*\((?:[^;()]|\((?:[^;()]|\([^;()]*\))*\))*\)\s*;/g;

function assertSide(s) {
    if (s.indexOf("++") !== -1) return true;
    if (RE_A09_CALL.test(s)) return true;
    if (RE_A09_COMP.test(s) && !RE_A09_CMP.test(s)) return true;
    for (let i = 0; i < s.length; i++) {
        const c = s[i];
        if (c === "-" && s[i + 1] === "-" && s[i + 2] !== ">") return true;
        if (c === "=" && !inSet(pc(s, i), "=!<>+-*/%&|^") && s[i + 1] !== "=") return true;
    }
    return false;
}

function r_A09() {
    const C = needCode();
    const { hp, hm, n } = lbHits(C, RE_A09_ASSERT, WORD_STR);
    for (let i = 0; i < n; i++) {
        const m = hm[i];
        const a = m.indexOf("(");
        const b = m.replace(/\)\s*;$/, "");
        if (assertSide(b.slice(a + 1))) hitC(hp[i]);
    }
}

function cLitLen(s) {
    let n = 0;
    const L = s.length;
    for (let i = 0; i < L; i++) {
        n++;
        if (s[i] !== "\\") continue;
        const c = s[++i];
        if (c === "x") {
            while (i + 1 < L && /^[0-9a-fA-F]$/.test(s[i + 1])) i++;
        } else if (c && /^[0-7]$/.test(c)) {
            for (let k = 0; k < 2 && i + 1 < L && /^[0-7]$/.test(s[i + 1]); k++) i++;
        }
    }
    return n;
}

const RE_A10 = /(strn(?:case)?cmp|memcmp)\s*\(\s*(?:[^,;"]+,\s*"(?:[^"\\\n]|\\[^\n])*"|"(?:[^"\\\n]|\\[^\n])*"\s*,\s*[^,;"]+)\s*,\s*[0-9]+\s*\)/g;
const RE_A10_LIT = /^"(?:[^"\\\n]|\\[^\n])*"/;

function r_A10() {
    const R = fctx.raw;
    const { pos, match, n } = scan(R, RE_A10);
    for (let i = 0; i < n; i++) {
        const p = pos[i];
        const m = match[i];
        if (!wb(R, p)) continue;
        const funcName = /^[a-z]+/.exec(m)[0];
        const rest = m.slice(m.indexOf('"'));
        const litMatch = RE_A10_LIT.exec(rest);
        if (!litMatch) continue;
        const lit = litMatch[0].slice(1, -1);
        const num = parseInt(/[0-9]+(?=\s*\)$)/.exec(m)[0], 10);
        const L = cLitLen(lit);
        if (funcName === "memcmp" ? (num < L || num > L + 1) : num < L) hitR(p);
    }
}

const RE_A11_CREAT = /(creat|dup)\s*\([^;{}]*\)\s*;/g;
const RE_A11_OPEN = /open(at)?\s*\((?:[^;()]|\([^;()]*\))*\)/g;
const RE_A11_OFLAG = /(^|[^A-Za-z0-9_])O_[A-Z]/;

function r_A11() {
    const C = needCode();
    let h = lbHits(C, RE_A11_CREAT, WORD_STR + ".>");
    for (let i = 0; i < h.n; i++) {
        if (/^dup[ \t]*\(/.test(h.hm[i]) && h.hm[i].indexOf(",") !== -1) continue;
        if (fnScope(h.hp[i]).toLowerCase().indexOf("cloexec") === -1) hitC(h.hp[i]);
    }
    h = lbHits(C, RE_A11_OPEN, WORD_STR + ".>");
    for (let i = 0; i < h.n; i++) {
        const m = h.hm[i];
        const a = m.slice(m.indexOf("(") + 1, -1);
        if (!RE_A11_OFLAG.test(a) || a.indexOf("O_CLOEXEC") !== -1) continue;
        if (fnScope(h.hp[i]).toLowerCase().indexOf("cloexec") !== -1) continue;
        hitC(h.hp[i]);
    }
}

const RE_A12 = /(socket|accept|pipe|socketpair)\s*\(/g;

function r_A12() {
    const C = needCode();
    const { hp, n } = lbHits(C, RE_A12, WORD_STR + ".>");
    for (let i = 0; i < n; i++) {
        const sc = fnScope(hp[i]).toLowerCase();
        if (sc.indexOf("cloexec") === -1 && sc.indexOf("sock_cloexec") === -1) hitC(hp[i]);
    }
}

const RE_PP_DIR = /^[ \t]*#[ \t]*(ifdef|ifndef|if|elif|else|endif)(?![A-Za-z0-9_])/;
const RE_WIN32_WORD = /(^|[^A-Za-z0-9_])_WIN32($|[^A-Za-z0-9_])/;
const RE_WIN32_NEG = /!\s*defined\s*\(?\s*_WIN32/;

function inWin32(idx) {
    const C = needCode();
    if (C.indexOf("_WIN32") === -1) return false;
    const cl = needCL();
    const W = [];
    const N = [];
    for (let i = 0; i < cl.n && cl.starts[i] < idx; i++) {
        const line = cl.lines[i];
        if (line.indexOf("#") === -1) continue;
        const m = RE_PP_DIR.exec(line);
        if (!m) continue;
        const k = m[1];
        const cond = line.slice(m[0].length);
        const has = RE_WIN32_WORD.test(cond);
        const neg = has && (k === "ifndef" || RE_WIN32_NEG.test(cond));
        if (k === "if" || k === "ifdef" || k === "ifndef") {
            W.push(has && !neg);
            N.push(neg);
        } else if (k === "elif") {
            if (W.length) {
                W[W.length - 1] = has && !neg;
                N[N.length - 1] = false;
            }
        } else if (k === "else") {
            if (W.length) {
                W[W.length - 1] = N[N.length - 1];
                N[N.length - 1] = false;
            }
        } else if (k === "endif") {
            if (W.length) { W.pop(); N.pop(); }
        }
    }
    for (let j = 0; j < W.length; j++) if (W[j]) return true;
    return false;
}

const RE_A13 = /(localtime|gmtime|ctime|asctime|getpwnam|getpwuid|getgrnam|getgrgid|gethostbyname|gethostbyaddr|inet_ntoa|ttyname|getlogin|strtok|strerror)\s*\(/g;

function r_A13() {
    const C = needCode();
    if (!MM_PREFILTER.A13.test(C)) return;
    const { hp, n } = lbHits(C, RE_A13, WORD_STR + ".>");
    for (let i = 0; i < n; i++) if (!inWin32(hp[i])) hitC(hp[i]);
}

const RE_A14 = /(rand|rand_r|srand|random|srandom|drand48|lrand48|mrand48|erand48)\s*\(/g;
function r_A14() {
    simpleC(RE_A14, WORD_STR + ".>");
}

const RE_STMT_ELSE = /(^|[^A-Za-z0-9_])else$/;
const RE_STMT_CTRL = /^\s*(\}\s*)?(else\s+)?(if|while|for)($|[^A-Za-z0-9_])/;

function stmtStart(idx) {
    const C = fctx.code;
    let i = idx - 1;
    while (i >= 0 && /\s/.test(C[i])) i--;
    if (i < 0) return true;
    const c = C[i];
    if (c === ";" || c === "{" || c === "}" || c === ":") return true;
    const s = C.slice(Math.max(0, i - 4), i + 1);
    if (RE_STMT_ELSE.test(s)) return true;
    if (c !== ")") return false;
    const cl = needCL();
    const line = cl.lines[cline(i) - 1];
    return RE_STMT_CTRL.test(line);
}

const RE_A15 = /JS_(Call|CallConstructor|Invoke|GetProperty|GetPropertyStr|GetPropertyUint32|GetPropertyInt64|GetPropertyValue|Eval|EvalFunction|EvalThis|NewObject[A-Za-z0-9_]*|NewArray|NewString[A-Za-z0-9_]*|NewError|NewCFunction[A-Za-z0-9_]*|ToString|ToObject|GetGlobalObject|ReadObject|PromiseResult|GetException)\s*\(/g;
const RE_A15_PRE = /(^|\n)[ \t]*(\(void\)\s*)?$/;

function r_A15() {
    const C = needCode();
    const { pos, n } = scan(C, RE_A15);
    for (let i = 0; i < n; i++) {
        const j = Math.max(0, pos[i] - 200);
        const pre = C.slice(j, pos[i]);
        const m = RE_A15_PRE.exec(pre);
        if (!m) continue;
        if (pre[m.index] !== "\n" && j > 0) continue;
        let p = j + m.index;
        if (C[p] === "\n") p++;
        if (stmtStart(p)) hitC(p);
    }
}

const RE_A16_ALLOC = /(js_malloc[A-Za-z0-9_]*|js_realloc[A-Za-z0-9_]*|js_strdup[A-Za-z0-9_]*|js_strndup|malloc|calloc|realloc|strdup|strndup)\s*\(/g;
const RE_A16_LHS = /[A-Za-z_][A-Za-z0-9_]*(->[A-Za-z0-9_]+)?\s*=\s*(\([^()]*\)\s*)?$/;
const RE_A16_VAR = /^[A-Za-z_][A-Za-z0-9_]*(->[A-Za-z0-9_]+)?/;
const RE_A16_BARE = /free\s*\(\s*[A-Za-z_][A-Za-z0-9_]*(->[A-Za-z0-9_]+)?\s*\)/g;
const RE_A16_JSF = /js_free[A-Za-z0-9_]*\s*\(\s*[A-Za-z0-9_]+\s*,\s*[A-Za-z_][A-Za-z0-9_]*(->[A-Za-z0-9_]+)?\s*\)/g;

function a16Freed(body, re, set) {
    const posMap = new Map();
    const { pos, match, n } = scan(body, re);
    for (let i = 0; i < n; i++) {
        if (inSet(pc(body, pos[i]), set)) continue;
        const v = match[i].replace(/^[^(]*\(\s*([A-Za-z0-9_]+\s*,\s*)?/, "").replace(/\s*\)$/, "");
        if (!posMap.has(v)) posMap.set(v, pos[i]);
    }
    return posMap;
}

function r_A16() {
    const fns = needFns();
    for (let fi = 0; fi < fns.length; fi++) {
        const f = fns[fi];
        const body = fnBody(f);
        if (body.indexOf("alloc") === -1 && body.indexOf("strdup") === -1 && body.indexOf("strndup") === -1) continue;
        if (body.indexOf("free") === -1) continue;
        const { pos, match, n } = scan(body, RE_A16_ALLOC);
        const kinds = new Map();
        const order = [];
        for (let i = 0; i < n; i++) {
            const j = Math.max(0, pos[i] - 400);
            const pre = body.slice(j, pos[i]);
            const m = RE_A16_LHS.exec(pre);
            if (!m) continue;
            const p = j + m.index;
            if (p > 0 && isWordCode(body.charCodeAt(p - 1))) continue;
            const v = RE_A16_VAR.exec(pre.slice(m.index))[0];
            const funcName = match[i].replace(/\s*\($/, "");
            const js = funcName.startsWith("js_") ? "js" : "libc";
            if (!kinds.has(v)) {
                kinds.set(v, js);
                order.push(v);
            } else if (kinds.get(v) !== js) {
                kinds.set(v, "mixed");
            }
        }
        if (!order.length) continue;
        const bare = a16Freed(body, RE_A16_BARE, WORD_STR + ".>");
        const jsf = a16Freed(body, RE_A16_JSF, WORD_STR);
        for (let k = 0; k < order.length; k++) {
            const v = order[k];
            const kind = kinds.get(v);
            if (kind === "mixed") continue;
            const found = kind === "js" ? bare.get(v) : jsf.get(v);
            if (found !== undefined) {
                hitFn(
                    f.open + found,
                    v + (kind === "js" ? " from js_* alloc, freed by free()" : " from libc alloc, freed by js_free()"),
                );
            }
        }
    }
}

const RE_A33 = /JS_DupValue(RT)?\s*\(\s*[A-Za-z0-9_>.-]+\s*,\s*JS_(PromiseResult|GetException|GetProperty|GetPropertyStr|GetPropertyUint32|GetPropertyInt64|GetPropertyValue|GetPrototype|GetClassProto|GetGlobalObject|GetModuleNamespace|Call|CallConstructor|Invoke|Eval|EvalFunction|EvalThis|New[A-Za-z0-9_]*|ToString|ToObject|ToPropertyKey|AtomToString|AtomToValue|ReadObject|ParseJSON|JSONStringify|DupValue)\s*\(/g;

function r_A33() {
    const C = needCode();
    const { pos, n } = scan(C, RE_A33);
    for (let i = 0; i < n; i++) hitC(pos[i]);
}

const RE_A32_ASSIGN = /[A-Za-z_][A-Za-z0-9_]*(->[A-Za-z0-9_]+)?\s*=[^=;{}][^;{}]*;/g;
const RE_A32_JS = /(^|[^A-Za-z0-9_])js_(strdup|strndup|malloc|mallocz|realloc)[A-Za-z0-9_]*\s*\(/;
const RE_A32_CSTR = /(^|[^A-Za-z0-9_])(JS_ToCString(Len)?|JS_AtomToCString|dyn_nat_cstring[A-Za-z0-9_]*)\s*\(/;
const RE_A32_FREEC = /JS_FreeCString\s*\([^;]*;/g;
const RE_A32_FREEJ = /js_free[A-Za-z0-9_]*\s*\([^;]*;/g;

function a32Frees(body, re, v) {
    const { match, n } = scan(body, re);
    for (let i = 0; i < n; i++) {
        const s = match[i].replace(/^[^,]*,/, "");
        const toks = s.split(/[^A-Za-z0-9_>-]+/);
        for (let j = 0; j < toks.length; j++) if (toks[j] === v) return true;
    }
    return false;
}

function r_A32() {
    const fns = needFns();
    for (let fi = 0; fi < fns.length; fi++) {
        const f = fns[fi];
        const body = fnBody(f);
        if (body.indexOf("CString") === -1 && body.indexOf("dyn_nat_cstring") === -1) continue;
        if (body.indexOf("js_str") === -1 && body.indexOf("js_malloc") === -1 && body.indexOf("js_realloc") === -1) continue;
        const { pos, match, n } = scan(body, RE_A32_ASSIGN);
        const own = new Map();
        const told = new Set();
        for (let i = 0; i < n; i++) {
            let k = RE_A32_JS.test(match[i]) ? 1 : 0;
            if (RE_A32_CSTR.test(match[i])) k += 2;
            if (!k) continue;
            const v = match[i].replace(/\s*=.*/, "");
            const val = (own.get(v) || 0) | k;
            own.set(v, val);
            if (val === 3 && !told.has(v) && !(a32Frees(body, RE_A32_FREEC, v) && a32Frees(body, RE_A32_FREEJ, v))) {
                told.add(v);
                hitFn(f.open + pos[i], `${v} is filled by both a js allocator and JS_ToCString: one release call is wrong`);
            }
        }
    }
}

const RE_U_ADD = /(size_t|unsigned|uint(?:8|16|32|64)_t|uintptr_t)/g;
const RE_U_DEL = /(ssize_t|int|long|int(?:8|16|32|64)_t|off_t|intptr_t|ptrdiff_t|double|float)/g;
const RE_U_PRE = /unsigned\s+(long\s+)?$/;
const RE_U_LL = /^\s+long\s+long/;
const RE_U_INT = /^\s+int/;
const RE_U_LONG = /^\s+long/;
const RE_U_CHAR = /^\s+char/;
const RE_U_SHORT = /^\s+short/;
const RE_U_NAME_ADD = /^\s+([A-Za-z_][A-Za-z0-9_]*)/;
const RE_U_NAME_DEL = /^\s+\**([A-Za-z_][A-Za-z0-9_]*)/;

function unsignedDecl(t, vars, add) {
    const { pos, match, n } = scan(t, add ? RE_U_ADD : RE_U_DEL);
    for (let i = 0; i < n; i++) {
        const p = pos[i];
        if (!wb(t, p)) continue;
        if (!add && RE_U_PRE.test(t.slice(Math.max(0, p - 24), p))) continue;
        const e = p + match[i].length;
        const rest = t.slice(e, e + 400);
        const opts = [];
        if (add && match[i] === "unsigned") {
            let m;
            if ((m = RE_U_LL.exec(rest))) opts.push(m[0].length);
            if ((m = RE_U_INT.exec(rest))) opts.push(m[0].length);
            if ((m = RE_U_LONG.exec(rest))) opts.push(m[0].length);
            if ((m = RE_U_CHAR.exec(rest))) opts.push(m[0].length);
            if ((m = RE_U_SHORT.exec(rest))) opts.push(m[0].length);
        }
        opts.push(0);
        for (let k = 0; k < opts.length; k++) {
            const o = rest.slice(opts[k]);
            const m = (add ? RE_U_NAME_ADD : RE_U_NAME_DEL).exec(o);
            if (!m) continue;
            const name = m[1];
            const c = o.slice(m[0].length).replace(/^\s+/, "");
            if (c === "" || inSet(c[0], ",;=)[")) {
                if (add) vars.add(name);
                else vars.delete(name);
                break;
            }
        }
    }
}

const RE_A19_A = /(<|>=)\s*0/g;
const RE_A19_B = /0\s*>\s*[A-Za-z_][A-Za-z0-9_]*/g;

function r_A19() {
    const fns = needFns();
    for (let fi = 0; fi < fns.length; fi++) {
        const f = fns[fi];
        const body = fnBody(f);
        if (body.indexOf("0") === -1 || (body.indexOf("<") === -1 && body.indexOf(">") === -1)) continue;
        const ap = [], av = [], ae = [];
        let sc = scan(body, RE_A19_A);
        for (let i = 0; i < sc.n; i++) {
            const e = sc.pos[i] + sc.match[i].length;
            if (inSet(ch(body, e), WORD_STR + ".")) continue;
            let p = sc.pos[i] - 1;
            while (p >= 0 && /\s/.test(body[p])) p--;
            const j = p;
            while (p >= 0 && isWordCode(body.charCodeAt(p))) p--;
            const v = body.slice(p + 1, j + 1);
            const start = p + 1;
            if (!/^[A-Za-z_]/.test(v) || inSet(pc(body, start), WORD_STR + ".>)")) continue;
            ap.push(start);
            av.push(v);
            ae.push(e);
        }
        const bp = [], bv = [], be = [];
        sc = scan(body, RE_A19_B);
        for (let i = 0; i < sc.n; i++) {
            const p = sc.pos[i];
            const e = p + sc.match[i].length;
            if (inSet(pc(body, p), WORD_STR + ".") || inSet(ch(body, e), WORD_STR + "(")) continue;
            const v = /[A-Za-z_][A-Za-z0-9_]*$/.exec(sc.match[i])[0];
            bp.push(p);
            bv.push(v);
            be.push(e);
        }
        if (ap.length + bp.length === 0) continue;
        const vars = new Set();
        unsignedDecl(f.params, vars, true);
        unsignedDecl(body, vars, true);
        unsignedDecl(f.params, vars, false);
        unsignedDecl(body, vars, false);
        if (vars.size === 0) continue;
        let a = 0, b = 0, last = -1;
        while (a < ap.length || b < bp.length) {
            let p, v, e;
            if (b >= bp.length || (a < ap.length && ap[a] < bp[b])) {
                p = ap[a]; v = av[a]; e = ae[a]; a++;
            } else {
                p = bp[b]; v = bv[b]; e = be[b]; b++;
            }
            if (p < last) continue;
            last = e;
            if (vars.has(v)) hitFn(f.open + p, `${v} is unsigned`);
        }
    }
}

const RE_A20_FORK = /v?fork\s*\(/g;
const RE_A20_EXIT = /exit\s*\(/g;

function r_A20() {
    const fns = needFns();
    for (let fi = 0; fi < fns.length; fi++) {
        const f = fns[fi];
        const body = fnBody(f);
        if (body.indexOf("fork") === -1 || lbFirst(body, RE_A20_FORK, WORD_STR + ".>") === -1) continue;
        const p = lbFirst(body, RE_A20_EXIT, WORD_STR + ".>");
        if (p !== -1) hitFn(f.open + p, "");
    }
}

const RE_A21_SAVE = /=\s*[A-Za-z0-9_>.-]*current_exception_is_uncatchable($|[^A-Za-z0-9_])/;
const RE_A21_RESTORE = /current_exception_is_uncatchable\s*=($|[^=])/;
const RE_A21_ASSIGN = /->current_exception\s*=\s*([A-Za-z_][A-Za-z0-9_]*)\s*;/g;

function r_A21() {
    const fns = needFns();
    for (let fi = 0; fi < fns.length; fi++) {
        const f = fns[fi];
        const body = fnBody(f);
        if (body.indexOf("->current_exception") === -1) continue;
        if (RE_A21_SAVE.test(body) && RE_A21_RESTORE.test(body)) continue;
        RE_A21_ASSIGN.lastIndex = 0;
        let m;
        while ((m = RE_A21_ASSIGN.exec(body)) !== null) {
            const v = m[1];
            if (/^JS_[A-Z_]+$/.test(v)) continue;
            const saveRe = new RegExp(`(^|[^A-Za-z0-9_])${ereEsc(v)}\\s*=\\s*[A-Za-z0-9_>.-]*->current_exception\\s*;`);
            if (!saveRe.test(body)) continue;
            hitFn(f.open + m.index, `restores ${v} without current_exception_is_uncatchable`);
        }
    }
}

const RE_A22 = /([A-Za-z0-9_]+)->u\.cfunc\.c_function\.([A-Za-z0-9_]+)\s*\(/g;
const RE_A22_EXEMPT = /^(js_call_c_function|js_call_cfunc_generic|js_c_function_data_call|js_iterator_step)$/;

function r_A22() {
    const C = needCode();
    if (C.indexOf("->u.cfunc.c_function.") === -1) return;
    RE_A22.lastIndex = 0;
    let m;
    while ((m = RE_A22.exec(C)) !== null) {
        const a = m[1], b = m[2];
        if (a === "mf_cf" || b === "f_f" || b === "f_f_f") continue;
        const f = fnAt(m.index);
        if (f && RE_A22_EXEMPT.test(f.name)) continue;
        hitC(m.index);
    }
}

const RE_A23 = /JS_FreeValue(RT)?\s*\(\s*[A-Za-z0-9_]+\s*,\s*JS_(Call|CallConstructor|Invoke)[A-Za-z0-9_]*\s*\(/g;
const RE_A23_CHK = /(^|[^A-Za-z0-9_])(JS_Has(Uncatchable)?Exception|dyn_exc_drop)($|[^A-Za-z0-9_])/;

function r_A23() {
    const C = needCode();
    const { hp, n } = lbHits(C, RE_A23, WORD_STR);
    for (let i = 0; i < n; i++) {
        const e = C.indexOf(";", hp[i]);
        if (e === -1 || !RE_A23_CHK.test(win(C, e, 160))) hitC(hp[i]);
    }
}

const RE_A27 = /dyn_res_wrap\s*\(/g;
const RE_A27_IF = /^\s*if\s*\(\s*JS_IsException\s*\(\s*[A-Za-z0-9_]+\s*\)\s*\)\s*/;
const RE_A27_BLK = /^(\{[^}]*\}|[^;]*;)/;

function r_A27() {
    const C = needCode();
    const { hp, hm, n } = lbHits(C, RE_A27, WORD_STR);
    for (let i = 0; i < n; i++) {
        const he = hp[i] + hm[i].length;
        const e = C.indexOf(";", he);
        if (e === -1) continue;
        let seg = C.slice(he, e);
        if (!/\)\s*$/.test(seg)) continue;
        seg = seg.replace(/\)\s*$/, "");
        const args = seg.split(",").map(trim);
        if (args.length < 5) continue;
        const after = win(C, e + 1, 320);
        const im = RE_A27_IF.exec(after);
        if (!im) continue;
        const bm = RE_A27_BLK.exec(after.slice(im[0].length));
        if (!bm) continue;
        const blk = bm[0];
        const re = new RegExp(`(^|[^A-Za-z0-9_])([A-Za-z0-9_]*(free|unref|close|destroy|release)|${ereEsc(args[4])})\\s*\\(\\s*${ereEsc(args[3])}\\s*[,)]`);
        if (re.test(blk)) hitC(hp[i]);
    }
}

const RE_A28 = /js_(malloc|mallocz|realloc)\s*\(\s*(ctx|c)\s*,/g;
const RE_A28_LHS = /([A-Za-z0-9_]+)\s*=\s*(\([^()]*\)\s*)?$/;
const RE_A28_REALLOC = /^\{?[\s\\]*[\[\]A-Za-z0-9_>.-]+\s*=\s*[A-Za-z0-9_]+\s*;/;
const RE_A28_OTHER = /(^|[^A-Za-z0-9_])goto($|[^A-Za-z0-9_])|TC_EXIT_CODE|tc_pending/;

function r_A28() {
    const C = needCode();
    if (C.indexOf("js_malloc") === -1 && C.indexOf("js_mallocz") === -1 && C.indexOf("js_realloc") === -1) return;
    const { pos, match, n } = scan(C, RE_A28);
    for (let i = 0; i < n; i++) {
        const s0 = Math.max(0, pos[i] - 300);
        const pre = C.slice(s0, pos[i]);
        const lm = RE_A28_LHS.exec(pre);
        if (!lm) continue;
        const p = s0 + lm.index;
        if (!wb(C, p)) continue;
        const v = lm[1];
        const fnm = match[i].replace(/\s*\(\s*(ctx|c)\s*,$/, "");
        const he = pos[i] + match[i].length;
        const e = C.indexOf(";", he);
        if (e === -1) continue;
        const after = C.slice(e + 1, e + 4001);
        const ifRe = new RegExp(`^[\\s\\\\]*if\\s*\\(\\s*${ereEsc(v)}\\s*\\)`);
        const im = ifRe.exec(after);
        if (!im) continue;
        let j = e + 1 + im[0].length;
        while (j < C.length && /[\s\\]/.test(C[j])) j++;
        let b;
        if (C[j] === "{") {
            const be = braceEnd(C, j);
            b = be >= 0 ? be + 1 : C.length;
        } else {
            const se = C.indexOf(";", j);
            b = se >= 0 ? se + 1 : 0;
        }
        const a = b > j ? C.slice(j, b) : "";
        if (fnm === "js_realloc" ? RE_A28_REALLOC.test(a) : RE_A28_OTHER.test(a)) hitC(p);
    }
}

const RE_A29_OPT = /presize|_try_|_opt_|optional|speculat|_hint|_prefetch|_warm/;

function r_A29() {
    const C = needCode();
    const { hp, n } = lbHits(C, RE_A28, WORD_STR + ".>");
    for (let i = 0; i < n; i++) {
        const f = fnAt(hp[i]);
        if (f && RE_A29_OPT.test(f.name)) hitC(hp[i]);
    }
}

const RE_A30 = /([A-Za-z0-9_]+)\s*=\s*dyn_fiber_start\s*\(/g;

function r_A30() {
    const C = needCode();
    RE_A30.lastIndex = 0;
    let m;
    while ((m = RE_A30.exec(C)) !== null) {
        if (!wb(C, m.index)) continue;
        const v = m[1];
        const e = C.indexOf(";", m.index);
        if (e === -1 || !new RegExp(`(^|[^A-Za-z0-9_])JS_IsException\\s*\\(\\s*${ereEsc(v)}\\s*\\)`).test(win(C, e, 260))) {
            hitC(m.index);
        }
    }
}

const RE_A31 = /js_loop_run_posts\s*\(/g;
const RE_A31_INT = /(^|[^A-Za-z0-9_])int\s+$/;
const RE_A31_FNLINE = /^[A-Za-z_].*\)\s*$/;
const RE_A31_FNCALL = /[A-Za-z0-9_]+\s*\(/g;
const RE_A31_OK = /JS_HasUncatchableException|goto\s+done/;

function r_A31() {
    const C = needCode();
    const cl = needCL();
    const { hp, n } = lbHits(C, RE_A31, WORD_STR);
    for (let i = 0; i < n; i++) {
        const p = hp[i];
        if (RE_A31_INT.test(C.slice(Math.max(0, p - 8), p))) continue;
        let name = "";
        for (let k = cline(p); k >= 1 && !name; k--) {
            let line = cl.lines[k - 1];
            const ls = cl.starts[k - 1];
            if (ls + line.length >= p) line = C.slice(ls, p);
            if (!RE_A31_FNLINE.test(line)) continue;
            RE_A31_FNCALL.lastIndex = 0;
            let m;
            while ((m = RE_A31_FNCALL.exec(line)) !== null) {
                const j = m.index;
                if (j > 0 && !iw(pc(line, j)) && !/[;=]/.test(line.slice(1, j))) {
                    name = m[0].replace(/\s*\($/, "");
                    break;
                }
            }
        }
        if (name === "js_loop_run_posts" || name === "js_std_loop_wait_posts") continue;
        if (!RE_A31_OK.test(win(C, p, 200))) hitC(p);
    }
}

const RE_C07 = /\/\*\*/g;

function r_C07() {
    const R = fctx.raw;
    const { pos, n } = scan(R, RE_C07);
    for (let i = 0; i < n; i++) {
        const c = R.indexOf("*/", pos[i] + 3);
        const o = R.indexOf("/**", pos[i] + 3);
        if (c === -1 || (o !== -1 && o < c)) hitR(pos[i]);
    }
}

const RE_C08_HDR = /(^|\n)[ \t]*(export\s+)?(declare\s+)?(abstract\s+)?(class|interface)\s+[A-Za-z_$][A-Za-z0-9_$]*[^{;\n]*\{/g;
const RE_C08_PROP = /^[ \t]*(readonly[ \t]+)?(static[ \t]+)?(readonly[ \t]+)?([A-Za-z_$][A-Za-z0-9_$]*)\??[ \t]*:/;

function dtsDup(s, start) {
    let depth = 1;
    let pd = 0;
    const seen = new Set();
    const len = s.length;
    for (let i = start; i < len; i++) {
        const c = s.charCodeAt(i);
        if (c === 40) pd++; // '('
        else if (c === 41) pd--; // ')'
        else if (c === 123) depth++; // '{'
        else if (c === 125) { // '}'
            if (--depth === 0) return false;
        } else if (c === 10 && depth === 1 && pd === 0) { // '\n'
            const m = RE_C08_PROP.exec(s.slice(i + 1, i + 401));
            if (m) {
                const st = m[2] ? "static " : "";
                const k = st + m[4];
                if (seen.has(k)) return true;
                seen.add(k);
            }
        }
    }
    return false;
}

function r_C08() {
    const R = fctx.raw;
    const { pos, match, n } = scan(R, RE_C08_HDR);
    let ts = null;
    for (let i = 0; i < n; i++) {
        let p = pos[i];
        if (match[i][0] === "\n") p++;
        if (ts === null) ts = mask(R, 1);
        if (dtsDup(ts, pos[i] + match[i].length)) hitR(p);
    }
}

function r_C04() {
    const R = fctx.raw;
    let p = R.indexOf("/**");
    while (p !== -1) {
        const e = R.indexOf("*/", p + 3);
        if (e === -1) break;
        const m = R.slice(p, e + 2);
        let nl = 0;
        for (let i = 0; i < m.length; i++) if (m.charCodeAt(i) === 10) nl++;
        if (nl >= 2) hitR(p);
        p = R.indexOf("/**", e + 2);
    }
}

const RE_C05_THROWS = /(^|[^a-z0-9_])throws?($|[^a-z0-9_])([^.;]*[^.;a-z0-9_])?(i\/o|eio|enoent|errno|network|connect[a-z0-9_]*|read|write|open[a-z0-9_]*|socket|disk|server|peer|timeout)($|[^a-z0-9_])/;
const RE_C05_REJECT = /(^|[^a-z0-9_])reject/;
const RE_C05_PROM = /\)\s*:\s*Promise\s*</;
const RE_C05_SYNC = /(^|[^a-z0-9_])(synchronously|sync)($|[^a-z0-9_])/;

function r_C05() {
    const R = fctx.raw;
    let p = R.indexOf("/**");
    const L = R.length;
    while (p !== -1) {
        const e = R.indexOf("*/", p + 3);
        if (e === -1) break;
        const m1 = R.slice(p + 3, e);
        let q = e + 2;
        while (q < L && /\s/.test(R[q])) q++;
        const a = R.indexOf(";", q);
        const b = R.indexOf("{", q);
        const k = a !== -1 && b !== -1 ? Math.min(a, b) : (a !== -1 ? a : b);
        if (k === -1) break;
        const m2 = R.slice(q, k);
        const low = m1.toLowerCase();
        if (RE_C05_THROWS.test(low) && !RE_C05_REJECT.test(low) && RE_C05_PROM.test(m2) && !RE_C05_SYNC.test(low)) {
            hitR(p);
        }
        p = R.indexOf("/**", k + 1);
    }
}

const RE_F19 = /((writeFile|appendFile|makeDir|mkdir)\s*\(\s*|(symlink|link|rename|copyFile)\s*\(\s*[^,()\n]+,\s*)("[^"'\n]+"|'[^"'\n]+')/g;
const RE_F19_ABS = /^([/$~]|\.\.?\/)/;
const RE_F19_OBJ = /([A-Za-z0-9_]+)\.\s*$/;
const RE_F19_MOD = /^(posix|fs|file|sys|F)$/;

function r_F19() {
    const C = needCode();
    const { pos, match, n } = scan(C, RE_F19);
    for (let i = 0; i < n; i++) {
        const p = pos[i];
        const m = match[i];
        if (!wb(C, p)) continue;
        const body = /[^"']*$/.exec(m.slice(0, -1))[0];
        if (RE_F19_ABS.test(body)) continue;
        const before = C.slice(Math.max(0, p - 24), p);
        const om = RE_F19_OBJ.exec(before);
        if (om && !RE_F19_MOD.test(om[1])) continue;
        hitC(p);
    }
}

const RE_E04_TO = /setTimeout\s*\(\s*(r|res|resolve|done|ok|wake)\s*,\s*([0-9]+)\s*\)/g;
const RE_E04_SL = /(posix\.)?(sleep|delay|wait)\s*\(\s*([0-9]+)\s*\)/g;

function r_E04() {
    const C = needCode();
    const ap = [], am = [];
    let sc = scan(C, RE_E04_TO);
    for (let i = 0; i < sc.n; i++) if (wb(C, sc.pos[i])) { ap.push(sc.pos[i]); am.push(sc.match[i]); }
    const bp = [], bm = [];
    sc = scan(C, RE_E04_SL);
    for (let i = 0; i < sc.n; i++) if (!inSet(pc(C, sc.pos[i]), WORD_STR + ".")) { bp.push(sc.pos[i]); bm.push(sc.match[i]); }
    let a = 0, b = 0, last = -1;
    while (a < ap.length || b < bp.length) {
        let p, m;
        if (b >= bp.length || (a < ap.length && ap[a] < bp[b])) { p = ap[a]; m = am[a]; a++; }
        else { p = bp[b]; m = bm[b]; b++; }
        if (p < last) continue;
        last = p + m.length;
        const num = parseInt(/[0-9]+(?=\s*\)$)/.exec(m)[0], 10);
        if (num >= 200) hitC(p);
    }
}

const RE_E05_A = /(Server\.(listen|create|bind)|listen[A-Za-z0-9_]*|bind|serve|create[A-Za-z0-9_]*Server|new\s+[A-Za-z0-9_]*Server)\s*\(\s*/g;
const RE_E05_PORT = /port\s*:\s*/g;
const RE_E05_B = /([{,][ \t]*port[ \t]*:[ \t]*)([1-9][0-9]{3,4})/g;
const RE_E05_CMT = /^\s*(\/\/|\*|#)/;
const RE_E05_PRE = /(Server|[Ll]isten|bind|[Ss]erve)[A-Za-z0-9_]*[ \t]*\([^;]*$/;
const RE_E05_VAR = /(const|let|var)[ \t]+[A-Za-z0-9_]+[ \t]*=[ \t]*$/;

function r_E05() {
    const C = needCode();
    const R = fctx.raw;
    let sc = scan(C, RE_E05_A);
    let last = -1;
    for (let i = 0; i < sc.n; i++) {
        const p = sc.pos[i];
        const h = sc.match[i];
        if (p < last) continue;
        if (/^(listen|bind|serve)/.test(h) && !wb(C, p)) continue;
        const e = p + h.length;
        let num = "";
        if (C[e] === "{") {
            let rest = C.slice(e + 1, e + 4001);
            const stop = /[}\n]/.exec(rest);
            if (stop) rest = rest.slice(0, stop.index);
            RE_E05_PORT.lastIndex = 0;
            let pm;
            while ((pm = RE_E05_PORT.exec(rest)) !== null) {
                if (!wb(rest, pm.index)) continue;
                const seg = C.slice(e + 1 + pm.index + pm[0].length, e + 1 + pm.index + pm[0].length + 8);
                const dm = /^[0-9]+/.exec(seg);
                if (dm && dm[0].length >= 4 && dm[0].length <= 5 && !iw(ch(seg, dm[0].length))) {
                    num = dm[0];
                    last = e + 1 + pm.index + pm[0].length + dm[0].length;
                    break;
                }
            }
        } else {
            const seg = C.slice(e, e + 8);
            const dm = /^[0-9]+/.exec(seg);
            if (dm && dm[0].length >= 4 && dm[0].length <= 5 && !iw(ch(seg, dm[0].length))) {
                num = dm[0];
                last = e + dm[0].length;
            }
        }
        const nval = parseInt(num, 10);
        if (!num || nval < 1024 || nval > 65535) continue;
        if (!RE_E05_CMT.test(rtext(cline(p)))) hitC(p);
    }
    RE_E05_B.lastIndex = 0;
    let m;
    while ((m = RE_E05_B.exec(R)) !== null) {
        const p = m.index;
        const num = parseInt(m[2], 10);
        const ln = cline(p);
        const pre = R.slice(Math.max(0, p - 240), p);
        if (!RE_E05_PRE.test(pre) && !(m[0][0] === "{" && RE_E05_VAR.test(pre))) continue;
        if (num >= 1024 && num <= 65535 && !iw(ch(R, p + m[0].length)) && !/^\s*(\/\/|\*|#)|connect/.test(rtext(ln))) {
            hitR(p);
        }
    }
}

const RE_F20_OK = /^#!\s*(\/usr\/bin\/env\s+bash|\/opt\/homebrew\/bin\/bash)($|[^A-Za-z0-9_])/;
const RE_F20_RSYNC = /rsync/g;
const RE_F20_FOR = /for\s+[A-Za-z0-9_]+\s+in\s+\$\{?[A-Za-z_][A-Za-z0-9_]*\}?/g;
const RE_F20_ZSH = /^#!.*[^A-Za-z0-9_]zsh/;

function r_F20() {
    const R = fctx.raw;
    const rl = needRL();
    const ok = RE_F20_OK.test(R.slice(0, 80));
    const ap = new Map();
    const az = new Set();
    for (let i = 0; i < rl.n; i++) {
        const line = rl.lines[i];
        if (!line.startsWith("#!")) continue;
        let m = RE_F20_ZSH.exec(line);
        if (m) {
            let k = m[0].length;
            while (k > 0 && iw(ch(line, k))) {
                m = RE_F20_ZSH.exec(line.slice(0, k - 1));
                k = m ? m[0].length : 0;
            }
            if (k) {
                ap.set(rl.starts[i], k);
                az.add(rl.starts[i]);
            }
        }
    }
    let sc = scan(R, RE_F20_RSYNC);
    for (let i = 0; i < sc.n; i++) {
        const p = sc.pos[i];
        if (wb(R, p) && we(R, p + 5) && !ap.has(p)) ap.set(p, 5);
    }
    sc = scan(R, RE_F20_FOR);
    for (let i = 0; i < sc.n; i++) {
        const p = sc.pos[i];
        if (!wb(R, p)) continue;
        const e = p + sc.match[i].length;
        const rest = R.slice(e, e + 200);
        if (/^\s*;/.test(rest) || /^[ \t\r\f\v]*(\n|$)/.test(rest) || /^\s+do($|[^A-Za-z0-9_])/.test(rest)) {
            ap.set(p, sc.match[i].length);
        }
    }
    const keys = Array.from(ap.keys()).sort((a, b) => a - b);
    let end = -1;
    for (let i = 0; i < keys.length; i++) {
        const p = keys[i];
        if (p < end) continue;
        end = p + ap.get(p);
        if (!ok || az.has(p)) hitR(p);
    }
}

const RE_F21_IMP = /from\s+["'][^"']*lib\/services\.js["']/;
const RE_F21_PORT = /55432|56379/g;

function r_F21() {
    const C = needCode();
    if (!RE_F21_IMP.test(fctx.raw)) return;
    const { pos, n } = scan(C, RE_F21_PORT);
    for (let i = 0; i < n; i++) {
        const p = pos[i];
        if (!wb(C, p) || !we(C, p + 5)) continue;
        if (!/^\s*(\/\/|\*)/.test(rtext(cline(p)))) hitC(p);
    }
}

const RE_F25 = /(v?fork|forkpty)\s*\(/g;

function r_F25() {
    const R = fctx.raw;
    const { pos, n } = scan(R, RE_F25);
    for (let i = 0; i < n; i++) if (wb(R, pos[i])) hitR(pos[i]);
}

const RE_ASAN_BAD_KEY = /^(detect_leaks|leak_check_at_exit|halt_on_error|detect_stack_use_after_return|detect_odr_violation|detect_container_overflow|alloc_dealloc_mismatch|new_delete_type_mismatch|poison_heap|replace_str|replace_intrin|intercept_[A-Za-z0-9_]+|report_globals|handle_segv|check_printf|exitcode)$/;
const RE_ASAN_SUPP = /(^|\/)tests\/asan_suppressions\.txt($|\$\{)/;
const RE_TSAN_BAD_KEY = /^(report_[A-Za-z0-9_]+|detect_deadlocks|report_bugs|exitcode)$/;
const RE_SANWEAK = /(ASAN|LSAN|UBSAN|MSAN|HWASAN|TSAN)_OPTIONS|-detect_leaks=0|-fsanitize-recover=|-fsanitize-(ignorelist|blacklist)=|-fno-sanitize=|__lsan_(disable|ignore_object|register_root_region)\s*\(|no_sanitize(_address|_undefined)?|LSAN_IGNORE_OBJECT/g;

function sanWeakAsan(which, val) {
    const parts = val.split(/[:,]/);
    for (let i = 0; i < parts.length; i++) {
        const e = parts[i].indexOf("=");
        if (e === -1) continue;
        const k = parts[i].slice(0, e).replace(/^[^A-Za-z_]+/, "");
        const v = parts[i].slice(e + 1);
        if (RE_ASAN_BAD_KEY.test(k) && (v === "0" || v === "false")) return true;
        const floor = k === "malloc_context_size" ? 30 : k === "quarantine_size_mb" ? 256 : k === "thread_local_quarantine_size_kb" ? 1024 : k === "redzone" ? 16 : 0;
        if (floor && /^[0-9]+$/.test(v) && parseInt(v, 10) < floor) return true;
        if (k === "suppressions" && !(which === "LSAN" && RE_ASAN_SUPP.test(v))) return true;
    }
    return false;
}

function sanWeakTsan(val) {
    const parts = val.split(/[\s:,]+/);
    for (let i = 0; i < parts.length; i++) {
        const e = parts[i].indexOf("=");
        if (e === -1) continue;
        const k = parts[i].slice(0, e);
        const v = parts[i].slice(e + 1);
        if (RE_TSAN_BAD_KEY.test(k) && (v === "0" || v === "false")) return true;
        if (k === "suppressions" || (k === "ignore_noninstrumented_modules" && (v === "1" || v === "true"))) return true;
    }
    return false;
}

function sanweak() {
    const R = fctx.raw;
    const { pos, match, n } = scan(R, RE_SANWEAK);
    let last = -1;
    for (let i = 0; i < n; i++) {
        const p = pos[i];
        const h = match[i];
        if (p < last) continue;
        const e = p + h.length;
        let weak = false;
        if (h.endsWith("_OPTIONS")) {
            if (!wb(R, p) || iw(ch(R, e))) continue;
            const rest = R.slice(e, e + 4000);
            const dm = /^["'`]?[ \t]*[:=][ \t]*/.exec(rest);
            if (!dm) continue;
            let len = dm[0].length;
            let val = rest.slice(len);
            const which = h.slice(0, -8);
            if (which === "TSAN") {
                const q = val[0];
                const qm = (q === '"' || q === "'" || q === "`") ? /^[^"'`\n]*/.exec(val.slice(1)) : null;
                if (qm && val[qm[0].length + 1] === q) {
                    last = e + len + qm[0].length + 2;
                    weak = sanWeakTsan(qm[0]);
                } else {
                    val = /^[^\s"'`;)]*/.exec(val)[0];
                    last = e + len + val.length;
                    weak = sanWeakTsan(val);
                }
            } else {
                const q = val[0];
                if (q === '"' || q === "'" || q === "`") { val = val.slice(1); len++; }
                val = /^[^\s"'`;)]*/.exec(val)[0];
                last = e + len + val.length;
                weak = sanWeakAsan(which, val);
            }
        } else if (h === "-detect_leaks=0") {
            if (inSet(pc(R, p), WORD_STR + "-") || iw(ch(R, e))) continue;
            weak = true;
            last = e;
        } else if (h.startsWith("__lsan_")) {
            if (!wb(R, p)) continue;
            weak = true;
            last = e;
        } else if (h.startsWith("no_sanitize") || h.startsWith("LSAN_IGNORE")) {
            if (!wb(R, p) || iw(ch(R, e))) continue;
            weak = true;
            last = e;
        } else {
            weak = true;
            last = e;
        }
        if (weak) hitR(p);
    }
}

function r_F23() { sanweak(); }
function r_F24() { sanweak(); }

const RE_F01 = /^#!\s*\/bin\/bash($|[^A-Za-z0-9_])/;
function r_F01() {
    if (RE_F01.test(fctx.raw)) hitR(0);
}

const RE_F02 = /(^|\n)\s*(setopt|unsetopt|zmodload|autoload\s+-U)|\$\{\([^)\s]+\)|print\s+(-[A-Za-z]+|--)($|\s)/g;

function r_F02() {
    const C = needCode();
    const { pos, match, n } = scan(C, RE_F02);
    for (let i = 0; i < n; i++) {
        let p = pos[i];
        const m = match[i];
        if (/(setopt|zmodload|autoload\s+-U)$/.test(m)) {
            if (iw(ch(C, p + m.length))) continue;
            if (m[0] === "\n") p++;
        } else if (m.startsWith("print")) {
            if (!wb(C, p)) continue;
        }
        hitC(p);
    }
}

const RE_F03 = /seq\s+(?:-[A-Za-z0-9_]+\s+\S+\s+)*(?:[0-9]+\s+)?(?:[0-9]+\s+)?([0-9]{6,})/g;

function r_F03() {
    const C = needCode();
    const { hp, hm, n } = lbHits(C, RE_F03, WORD_STR);
    for (let i = 0; i < n; i++) {
        const m = hm[i];
        if (iw(ch(C, hp[i] + m.length))) continue;
        const num = parseInt(/[0-9]+$/.exec(m)[0], 10);
        if (num >= 100000) hitC(hp[i]);
    }
}

const RE_F04 = /head\s+(-[nc]\s*-[0-9]+|--(lines|bytes)=-[0-9]+)/g;
function r_F04() {
    simpleC(RE_F04, WORD_STR);
}

const RE_F05_SED = /sed\s+/g;
const RE_F05_INPLACE = /sed(\s+-[A-Za-z]+)*\s+--in-place($|\s)/g;
const RE_F05_AFTER = /^\s+(-e($|[^A-Za-z0-9_])|-E($|[^A-Za-z0-9_])|['"][^'"\s]*[/|#,!]|[0-9$,]*[pdq]($|\s))/;

function r_F05() {
    const C = needCode();
    let h = lbHits(C, RE_F05_SED, WORD_STR);
    for (let i = 0; i < h.n; i++) {
        const p = h.hp[i];
        let off = p + h.hm[i].length;
        const ends = [];
        while (true) {
            const rest = C.slice(off, off + 200);
            const fm = /^-[a-zA-Z]+/.exec(rest);
            if (!fm) break;
            const k = fm[0].length;
            ends.push(off + k);
            const ws = /^\s+/.exec(rest.slice(k));
            if (!ws) break;
            off += k + ws[0].length;
        }
        let got = false;
        for (let k = ends.length - 1; k >= 0 && !got; k--) {
            if (C[ends[k] - 1] !== "i") continue;
            if (RE_F05_AFTER.test(C.slice(ends[k], ends[k] + 400))) got = true;
        }
        if (got) hitC(p);
    }
    h = lbHits(C, RE_F05_INPLACE, WORD_STR);
    for (let i = 0; i < h.n; i++) hitC(h.hp[i]);
}

const RE_PS_CMT = /^[ \t]*(#($|[^!])|\/\/)/;
const RE_PERL = /perl/g;
const RE_GSED = /g?sed[ \t]+/g;

function psComment(p) {
    const cl = needCL();
    const k = cline(p);
    return RE_PS_CMT.test(fctx.code.slice(cl.starts[k - 1], p));
}

function perlSedHits() {
    const C = needCode();
    if (C.indexOf("perl") !== -1) {
        const h = lbHits(C, RE_PERL, WORD_STR + ".-");
        for (let i = 0; i < h.n; i++) {
            const nc = ch(C, h.hp[i] + 4);
            if (iw(nc) || nc === "-" || psComment(h.hp[i])) continue;
            hitC(h.hp[i]);
        }
    }
    if (C.indexOf("sed") !== -1) {
        const h = lbHits(C, RE_GSED, WORD_STR + ".-");
        for (let i = 0; i < h.n; i++) {
            const p = h.hp[i];
            let off = p + h.hm[i].length;
            let got = false;
            while (true) {
                const rest = C.slice(off, off + 300);
                if (rest.startsWith("--in-place")) { got = true; break; }
                const fm = /^-[A-Za-z]+/.exec(rest);
                if (!fm) break;
                const tok = fm[0];
                if (tok.indexOf("i") !== -1) { got = true; break; }
                off += tok.length;
                const ws = /^[ \t]+/.exec(C.slice(off, off + 300));
                if (!ws) break;
                off += ws[0].length;
                if (/[ef]$/.test(tok)) {
                    const arg = /^('[^']*'|"[^"]*"|[^ \t\n]+)[ \t]+/.exec(C.slice(off, off + 300));
                    if (!arg) break;
                    off += arg[0].length;
                }
            }
            if (got && !psComment(p)) hitC(p);
        }
    }
}

function r_F29() { perlSedHits(); }
function r_F30() { perlSedHits(); }

const RE_F06_PRIV = new RegExp(`["'\`=]/private${SLASH_TMP}/`, "g");
const RE_F06_TMP = new RegExp(SLASH_TMP, "g");

function r_F06() {
    const R = fctx.raw;
    let sc = scan(R, RE_F06_PRIV);
    for (let i = 0; i < sc.n; i++) hitR(sc.pos[i] + 1);
    sc = scan(R, RE_F06_TMP);
    for (let i = 0; i < sc.n; i++) {
        const p = sc.pos[i];
        const c = pc(R, p);
        if (inSet(c, WORD_STR + ".$/{}-")) continue;
        if (c === '"' || c === "'" || c === "`") {
            let j = p - 2;
            while (j >= 0 && /\s/.test(R[j])) j--;
            if (j >= 0 && R[j] === "+") continue;
        }
        const after = ch(R, p + 4);
        if (after !== "/" && iw(after)) continue;
        hitR(p);
    }
}

const RE_F07_PIP = /pip3?\s+install/g;
const RE_F07_PY = new RegExp(`${PY_WORD}3?`, "g");
const RE_F07_ARGS = /^\s+(-[A-Za-z]|\S+\.py($|[^A-Za-z0-9_]))/;

function r_F07() {
    const C = needCode();
    const cl = needCL();
    const bang = new Map();
    for (let i = 0; i < cl.n; i++) {
        const line = cl.lines[i];
        if (!line.startsWith("#!")) continue;
        let k = 0;
        let pos = 0;
        while (true) {
            const e = line.indexOf(PY_WORD, pos);
            if (e === -1) break;
            if (!iw(pc(line, e))) k = e + 6;
            pos = e + 1;
        }
        if (k) bang.set(cl.starts[i], k);
    }
    const h = lbHits(C, RE_F07_PIP, WORD_STR + ".-");
    for (let i = 0; i < h.n; i++) hitC(h.hp[i]);
    for (let i = 0; i < cl.n; i++) if (bang.has(cl.starts[i])) hitC(cl.starts[i]);
    const sc = scan(C, RE_F07_PY);
    for (let i = 0; i < sc.n; i++) {
        const p = sc.pos[i];
        const k = cline(p);
        const ls = cl.starts[k - 1];
        if (bang.has(ls) && p < ls + bang.get(ls)) continue;
        if (inSet(pc(C, p), WORD_STR + ".-")) continue;
        const e = p + sc.match[i].length;
        if (RE_F07_ARGS.test(win(C, e, 400))) hitC(p);
    }
}

const RE_F08_A = /(^|\n)[ \t]*(local|export|declare|readonly|echo|printf)([^A-Za-z0-9_\n][^\n]*)?\$\([^\n]*\n[^\n]*\$\?|(local|export|declare|readonly)\s+[A-Za-z0-9_]+=\$\([^\n]*\)\s*;[^\n]*\$\?|\$\([^\n]*\)\s*\|[^\n]*;\s*[A-Za-z0-9_]+=\$\?/g;
const RE_F08_B = /(^|\n)[ \t]*[A-Za-z_][A-Za-z0-9_]*="?\$\([^\n)]*[^|\n)]\|[^|\n)][^\n)]*\)"?[ \t]*\n[ \t]*[A-Za-z_][A-Za-z0-9_]*="?\$\?/g;

function r_F08() {
    const R = fctx.raw;
    let sc = scan(R, RE_F08_A);
    for (let i = 0; i < sc.n; i++) {
        let p = sc.pos[i];
        if (sc.match[i][0] === "\n") p++;
        hitR(p);
    }
    sc = scan(R, RE_F08_B);
    for (let i = 0; i < sc.n; i++) {
        let p = sc.pos[i];
        if (sc.match[i][0] === "\n") p++;
        if (R.indexOf("pipefail") === -1) hitR(p);
    }
}

const RE_F16_SIMPLE = /^\s*[A-Za-z_][A-Za-z0-9_]*="?\$\((?:[^()]|\([^()]*\))*\)"?\s*$/;

function statusAfterSubst(line) {
    if (/^\s*#/.test(line)) return false;
    let s = line.replace(/'[^']*'/g, "''").replace(/\$\(\((?:[^()]|\([^()]*\))*\)\)/g, "0");
    const seg = [];
    const sep = [];
    let cur = "";
    let d = 0;
    for (let i = 0; i < s.length; i++) {
        const c = s[i];
        const two = s.slice(i, i + 2);
        if (two === "$(") { d++; cur += two; i++; continue; }
        if (c === "(" && d > 0) { d++; cur += c; continue; }
        if (c === ")" && d > 0) { d--; cur += c; continue; }
        if (d === 0 && (two === "&&" || two === "||")) { seg.push(cur); sep.push(two); cur = ""; i++; continue; }
        if (d === 0 && c === ";") { seg.push(cur); sep.push(";"); cur = ""; continue; }
        cur += c;
    }
    seg.push(cur);
    for (let k = 0; k < seg.length; k++) {
        const q = seg[k].indexOf("$?");
        if (q === -1) continue;
        const sub = seg[k].indexOf("$(");
        if (sub !== -1 && sub < q) return true;
        for (let j = 0; j < k; j++) {
            if (seg[j].indexOf("$(") === -1) continue;
            if (j === k - 1 && sep[j] === ";" && RE_F16_SIMPLE.test(seg[j]) && (/="\$/.test(seg[j]) === /\)"\s*$/.test(seg[j]))) continue;
            return true;
        }
    }
    return false;
}

function r_F16() {
    const rl = needRL();
    for (let i = 0; i < rl.n; i++) {
        if (rl.lines[i].indexOf("$?") !== -1 && statusAfterSubst(rl.lines[i])) hitR(rl.starts[i]);
    }
}

const RE_F10 = /grep\s+(?:-[a-zA-Z]*\s+)*(?:-[a-zA-Z]*P|--perl-regexp)/g;
function r_F10() { simpleC(RE_F10, WORD_STR); }

const RE_F11 = /date[^\n|;]*\+[^\s|;]*%N/g;
function r_F11() {
    const C = needCode();
    const { hp, n } = lbHits(C, RE_F11, WORD_STR);
    for (let i = 0; i < n; i++) if (!iw(ch(C, hp[i] + 4))) hitC(hp[i]);
}

const RE_F12 = /stat\s+(-c|--format|--printf)/g;
function r_F12() {
    const C = needCode();
    const cl = needCL();
    const { hp, hm, n } = lbHits(C, RE_F12, WORD_STR);
    for (let i = 0; i < n; i++) {
        if (!iw(ch(C, hp[i] + hm[i].length)) && !/stat\s+-f/.test(cl.lines[cline(hp[i]) - 1])) hitC(hp[i]);
    }
}

const RE_F13 = /find[^\n|;]*\s-printf/g;
function r_F13() {
    const C = needCode();
    const { hp, hm, n } = lbHits(C, RE_F13, WORD_STR);
    for (let i = 0; i < n; i++) {
        if (!iw(ch(C, hp[i] + 4)) && !iw(ch(C, hp[i] + hm[i].length))) hitC(hp[i]);
    }
}

const RE_F14 = /nproc/g;
function r_F14() {
    const C = needCode();
    const cl = needCL();
    const { hp, n } = lbHits(C, RE_F14, WORD_STR + "-");
    for (let i = 0; i < n; i++) {
        if (!iw(ch(C, hp[i] + 5)) && !/sysctl|getconf|\|\||command -v/.test(cl.lines[cline(hp[i]) - 1])) hitC(hp[i]);
    }
}

const RE_F15_OK = /^\s*timeout\s*\(\)|gtimeout|command -v timeout|type timeout/;
const RE_F15 = /(^|\n|[;&|(]\s*|\$\(\s*)timeout\s+-?[0-9k]/g;

function r_F15() {
    const C = needCode();
    const cl = needCL();
    let fileOk = false;
    for (let i = 0; i < cl.n; i++) {
        if (RE_F15_OK.test(cl.lines[i])) { fileOk = true; break; }
    }
    if (fileOk) return;
    const { pos, match, n } = scan(C, RE_F15);
    for (let i = 0; i < n; i++) {
        let p = pos[i];
        if (match[i][0] === "\n") p++;
        hitC(p);
    }
}

const RE_SH_KW = /(while|until|for|select|done|do)/g;

function shPollLoop(idx) {
    const lines = fctx.raw.slice(0, idx).split("\n");
    const pend = [];
    const st = [];
    for (let i = 0; i < lines.length; i++) {
        if (/^\s*#/.test(lines[i])) continue;
        const s = lines[i].replace(/'[^']*'|"([^"\\]|\\.)*"/g, '""').replace(/\s#.*$/, "");
        const sc = scan(s, RE_SH_KW);
        let last = 0;
        for (let k = 0; k < sc.n; k++) {
            const w = sc.match[k];
            const e = sc.pos[k] + w.length;
            const nxt = ch(s, e);
            if (nxt !== "" && !/^[\s;)|&>]$/.test(nxt)) continue;
            const pre = s.slice(0, sc.pos[k]).replace(/\s+$/, "");
            let from;
            if (pre === "") from = 0;
            else if (/[;&|]$/.test(pre)) from = pre.length - 1;
            else {
                const km = /(then|else|do)$/.exec(pre);
                if (km && wb(pre, km.index)) from = km.index;
                else continue;
            }
            if (from < last) continue;
            last = e;
            if (w === "do") st.push(pend.length ? pend.pop() : "?");
            else if (w === "done") { if (st.length) st.pop(); }
            else pend.push(w);
        }
    }
    for (let j = 0; j < st.length; j++) if (st[j] === "while" || st[j] === "until") return true;
    return false;
}

const RE_SH_WAIT = /(^|[;&|(\s])wait($|[\s;)])|(^|[^A-Za-z0-9_])wait-for\.sh($|[^A-Za-z0-9_])/;

function shHasWait(idx) {
    const lines = fctx.raw.slice(idx + 1).split("\n");
    for (let i = 0; i < lines.length; i++) {
        if (/^\s*#/.test(lines[i]) || lines[i].indexOf("wait") === -1) continue;
        const s = lines[i].replace(/"([^"\\]|\\.)*"|'[^']*'/g, '""').replace(/\s#.*$/, "");
        if (RE_SH_WAIT.test(s)) return true;
    }
    return false;
}

function shHeredocs() {
    if (fctx.heredocs !== null) return fctx.heredocs;
    const rl = needRL();
    const hd = [];
    for (let i = 0; i < rl.n - 1; i++) {
        const line = rl.lines[i];
        if (line.indexOf("<<") === -1) continue;
        let off = 0;
        while (true) {
            const p = line.indexOf("<<", off);
            if (p === -1) break;
            off = p + 1;
            const pre = line.slice(0, p);
            if (pre.indexOf("#") !== -1) break;
            if (pc(line, p) === "<" || ch(line, p + 2) === "<") continue;
            let rest = line.slice(p + 2);
            if (!/^-?\s*["']?[A-Za-z_]/.test(rest)) continue;
            const dash = rest[0] === "-";
            if (dash) rest = rest.slice(1);
            rest = rest.replace(/^\s*/, "");
            let q = rest[0];
            if (q === '"' || q === "'") rest = rest.slice(1);
            else q = "";
            const nm = /^[A-Za-z_][A-Za-z0-9_]*/.exec(rest);
            if (!nm) continue;
            const name = nm[0];
            rest = rest.slice(name.length);
            if (q !== "") {
                if (rest[0] !== q) continue;
                rest = rest.slice(1);
            }
            if (/(^|[\s;|&(])(bash|sh|dash|zsh)\s+(-\S+\s*)*$|(^|[\s;|&(])(bash|sh|dash|zsh)$/.test(pre) ||
                /\|\s*(bash|sh|dash|zsh)($|[^A-Za-z0-9_])/.test(rest)) break;
            const start = rl.starts[i + 1];
            let end = fctx.raw.length;
            const endRe = new RegExp(`^${dash ? "\t*" : ""}${ereEsc(name)}$`);
            for (let j = i + 1; j < rl.n; j++) {
                if (endRe.test(rl.lines[j])) { end = rl.starts[j]; break; }
            }
            hd.push([start, end]);
            break;
        }
    }
    fctx.heredocs = hd;
    return hd;
}

const RE_PKILL_PARENT = /^pkill(\s+(--signal(=|\s+)\S+|-s\s+\S+|-\S+))*\s+(-[A-Za-z]*P($|[^A-Za-z0-9_])|--parent($|[^A-Za-z0-9_]))/;

function agentHygiene(p, m) {
    const rl = needRL();
    const ln = rline(p);
    const line = rl.lines[ln - 1];
    const pre = line.slice(0, p - rl.starts[ln - 1]);
    if (/^\s*(#|\/\/|\*)/.test(line)) return false;
    if (fctx.isSh) {
        const hd = shHeredocs();
        for (let k = 0; k < hd.length; k++) if (p >= hd[k][0] && p < hd[k][1]) return false;
    }
    if (m === "pkill" || m === "killall") {
        if (!fctx.isSh && !/["'`][^"'`]*$/.test(pre)) return false;
        if (m === "killall") return true;
        const rest = line.slice(pre.length).replace(/["'`,[\]]/g, " ");
        return !RE_PKILL_PARENT.test(rest);
    }
    if (!fctx.isSh) return false;
    let dq = 0;
    for (let i = 0; i < pre.length; i++) if (pre[i] === '"') dq++;
    if (dq % 2 === 1) return false;
    const t = pre.replace(/"[^"]*"/g, "");
    let sq = 0;
    for (let i = 0; i < t.length; i++) if (t[i] === "'") sq++;
    if (sq % 2 === 1) return false;
    if (m.startsWith("sleep")) return shPollLoop(p);
    return !shHasWait(p);
}

const RE_HYGIENE = /pkill|killall|sleep|&/g;

function hygiene() {
    const R = fctx.raw;
    const { pos, match, n } = scan(R, RE_HYGIENE);
    for (let i = 0; i < n; i++) {
        const p = pos[i];
        const w = match[i];
        const e = p + w.length;
        const c = pc(R, p);
        let m = w;
        if (w === "pkill" || w === "killall") {
            if (inSet(c, WORD_STR + ".-") || inSet(ch(R, e), WORD_STR + ".-")) continue;
        } else if (w === "sleep") {
            if (inSet(c, WORD_STR + "./-")) continue;
            const sm = /^[ \t]+[0-9.$]/.exec(R.slice(e, e + 80));
            if (!sm) continue;
            m = w + sm[0];
        } else {
            if (inSet(c, "&>|<\\") || inSet(ch(R, e), "&>")) continue;
            if (!/^[ \t]*(\n|\r|$|#|[A-Za-z0-9_$])/.test(R.slice(e, e + 200))) continue;
        }
        if (agentHygiene(p, m)) hitR(p);
    }
}

function r_F27() { hygiene(); }
function r_F28() { hygiene(); }

const RE_G01 = /--memory-limit|js_setmemorylimit|dynajsc|js_dumpmemoryusage|js_std_eval_binary[a-z0-9_]*|dynajs/g;
const G01_FLAGS = ["--trace", "--dump", "--quit", "--include", "--strip-source", "--script", "--strict"];

function r_G01() {
    const low = fctx.raw.toLowerCase();
    const { pos, match, n } = scan(low, RE_G01);
    let last = -1;
    for (let i = 0; i < n; i++) {
        const p = pos[i];
        const w = match[i];
        let e = p + w.length;
        if (p < last) continue;
        if (w === "--memory-limit") {
            if (iw(ch(low, e))) continue;
        } else if (w.startsWith("js_std_eval_binary")) {
            if (!wb(low, p)) continue;
        } else if (w !== "dynajs") {
            if (!wb(low, p) || iw(ch(low, e))) continue;
        } else {
            if (!wb(low, p) || iw(ch(low, e))) continue;
            let rest = low.slice(e, e + 65536);
            const nl = rest.indexOf("\n");
            if (nl !== -1) rest = rest.slice(0, nl + 1);
            let best = 0;
            for (let j = 0; j < G01_FLAGS.length; j++) {
                const fl = G01_FLAGS[j];
                let off = 0;
                while (true) {
                    const q = rest.indexOf(fl, off);
                    if (q === -1) break;
                    off = q + 1;
                    if (q === 0) continue;
                    const c = rest[q - 1];
                    const nx = ch(rest, q + fl.length);
                    if (c !== "" && !/^[\s"'[,]$/.test(c)) continue;
                    if (nx !== "" && !/^[\s"',\]]$/.test(nx)) continue;
                    if (q + fl.length > best) best = q + fl.length;
                }
            }
            if (!best) continue;
            e = e + best;
        }
        last = e;
        hitR(p);
    }
}

const RE_FNV_LIKE = /(xxh|XXH|hash64|hash32|wyhash|siphash|murmur|fnv|FNV)|._seeded$/;
const RE_A25_CALL = /([A-Za-z0-9_]+)\s*\(/g;
const RE_A25_LIT = /^\s*(\(\s*u?int[0-9]*_t\s*\)\s*)?(0x[0-9a-fA-F]+|[0-9]+)[uUlL]*\s*$/;

function r_A25() {
    const C = needCode();
    RE_A25_CALL.lastIndex = 0;
    let m;
    while ((m = RE_A25_CALL.exec(C)) !== null) {
        const p = m.index;
        const name = m[1];
        if (!RE_FNV_LIKE.test(name) || inSet(pc(C, p), WORD_STR + ".>")) continue;
        if (/^\s*#/.test(rtext(cline(p)))) continue;
        const op = p + m[0].length - 1;
        const cl = closeParen(C, op);
        if (cl === -1) continue;
        const args = C.slice(op + 1, cl).split(",");
        if (args.length >= 2 && RE_A25_LIT.test(args[args.length - 1])) hitC(p);
    }
}

const RE_UB_TRIV = /^([-+]?[01][uUlL]*|NULL|false|true)?$/;

function upperBound(cond, v) {
    const atoms = cond.split(/&&|\|\|/);
    for (let i = 0; i < atoms.length; i++) {
        const atom = atoms[i];
        const L = atom.length;
        let clen = 0;
        let k = -1;
        for (let j = 0; j < L && !clen; j++) {
            const c = atom[j];
            if (c !== "<" && c !== ">" && c !== "=" && c !== "!") continue;
            if (inSet(pc(atom, j), "-<>=!")) continue;
            const nx = ch(atom, j + 1);
            if (c === "<" || c === ">") {
                if (nx === "=" && !inSet(ch(atom, j + 2), "<>=")) clen = 2;
                else if (!inSet(nx, "<>=")) clen = 1;
            } else if (nx === "=" && !inSet(ch(atom, j + 2), "<>=")) {
                clen = 2;
            }
            if (clen) k = j;
        }
        if (!clen) continue;
        const l = atom.slice(0, k);
        const r = atom.slice(k + clen);
        const inl = usesVar(l, v, WORD_STR + ".>&", true);
        const inr = usesVar(r, v, WORD_STR + ".>&", true);
        if (inl === inr) continue;
        const other = (inl ? r : l).replace(/[()\s]/g, "");
        if (!RE_UB_TRIV.test(other)) return true;
    }
    return false;
}

function stmtOf(s, i) {
    for (let j = i - 1; j >= 0; j--) {
        const c = s[j];
        if (c === ";" || c === "{" || c === "}") return j + 1;
    }
    return 0;
}

const RE_A26_HAS_ALLOC = /alloc[A-Za-z0-9_]*\s*\(/;
const RE_A26_HAS_RD = /(rd|read|get|load|src|take|pull|fetch|parse|decode)|\+\+/;
const RE_A26_A_TEST = /(rd|read|get|load|take|pull|fetch|parse|decode)_?(u|i|uint|int|be|le)?_?(8|16|24|32|64|varint|uleb|leb|len|size|count)|\+\+/;
const RE_A26_B_TEST = /(rd|read|get|load|src|take|pull|fetch|parse|decode)[A-Za-z0-9_]*(le|be|u8|u16|u32|u64|varint|uleb|leb128|len|size|count)/;
const RE_A26_ASSIGN = /([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(?:\([^()]*\)\s*)?(?:\*\s*[A-Za-z_][A-Za-z0-9_]*\s*\+\+|([A-Za-z0-9_]+)\s*\()/g;
const RE_A26_NAME_A = /(rd|read|get|load|take|pull|fetch|parse|decode)_?(u|i|uint|int|be|le)?_?(8|16|24|32|64|varint|uleb|leb|len|size|count)/;
const RE_A26_CALL = /([A-Za-z0-9_]+)\s*\(/g;
const RE_A26_OUTPARAM = /&\s*([A-Za-z_][A-Za-z0-9_]*)\s*(?=$|[,)])/g;
const RE_A26_ALLOC = /(malloc|calloc|realloc|js_malloc[A-Za-z0-9_]*|js_mallocz[A-Za-z0-9_]*|js_realloc[A-Za-z0-9_]*|dyn_[A-Za-z0-9_]*(?:alloc|calloc)[A-Za-z0-9_]*)\s*\(/g;
const RE_A26_COND = /(if|while)\s*\(|\?/g;
const PAD_PARENS = ")".repeat(64);

function r_A26() {
    const fns = needFns();
    for (let fi = 0; fi < fns.length; fi++) {
        const f = fns[fi];
        const body = fnBody(f);
        if (!RE_A26_HAS_ALLOC.test(body) || !RE_A26_HAS_RD.test(body)) continue;
        const a26a = RE_A26_A_TEST.test(body);
        const a26b = RE_A26_B_TEST.test(body);
        if (!a26a && !a26b) continue;
        const rv = [], rat = [], rst = [];
        if (a26a) {
            RE_A26_ASSIGN.lastIndex = 0;
            let m;
            while ((m = RE_A26_ASSIGN.exec(body)) !== null) {
                const p = m.index;
                if (inSet(pc(body, p), WORD_STR + ".>")) continue;
                if (m[2] !== undefined && !RE_A26_NAME_A.test(m[2])) continue;
                rv.push(m[1]);
                rat.push(p + m[0].length);
                rst.push(stmtOf(body, p));
            }
        }
        if (a26b) {
            RE_A26_CALL.lastIndex = 0;
            let m;
            while ((m = RE_A26_CALL.exec(body)) !== null) {
                const p = m.index;
                const name = m[1];
                if (!RE_A26_B_TEST.test(name) || !wb(body, p)) continue;
                const op = p + m[0].length - 1;
                const e = closeParen(body, op);
                if (e === -1) continue;
                const args = body.slice(op + 1, e);
                RE_A26_OUTPARAM.lastIndex = 0;
                let om;
                while ((om = RE_A26_OUTPARAM.exec(args)) !== null) {
                    rv.push(om[1]);
                    rat.push(e + 1);
                    rst.push(stmtOf(body, p));
                }
            }
        }
        if (!rv.length) continue;
        const allocs = lbHits(body, RE_A26_ALLOC, WORD_STR + ".>");
        for (let i = 0; i < allocs.n; i++) {
            const p = allocs.hp[i];
            const op = p + allocs.hm[i].length - 1;
            const cl = closeParen(body, op);
            if (cl === -1) continue;
            const args = body.slice(op + 1, cl);
            for (let k = 0; k < rv.length; k++) {
                const v = rv[k];
                if (rat[k] > p || !usesVar(args, v, WORD_STR + ".>", true)) continue;
                const span = body.slice(rst[k], p);
                const guardRe = new RegExp(`(left|remain|charge|avail|need|check|bound|limit|room|fits|enough)[A-Za-z0-9_]*\\s*\\(([^;]*[^A-Za-z0-9_.>;])?${ereEsc(v)}($|[^A-Za-z0-9_])`);
                let guarded = guardRe.test(body.slice(rat[k], Math.max(rat[k], p)));
                if (!guarded) {
                    const sp = scan(span, RE_A26_COND);
                    for (let j = 0; j < sp.n && !guarded; j++) {
                        let cond;
                        if (sp.match[j] === "?") {
                            let s0 = -1;
                            for (let x = sp.pos[j]; x >= 0; x--) if (span[x] === ";") { s0 = x; break; }
                            for (let x = sp.pos[j] - 1; x > s0; x--) {
                                if (span[x] === "=" && !inSet(pc(span, x), "=!<>") && span[x + 1] !== "=") { s0 = x; break; }
                            }
                            cond = span.slice(s0 + 1, sp.pos[j]);
                        } else {
                            if (!wb(span, sp.pos[j])) continue;
                            const y = span + PAD_PARENS;
                            const e = closeParen(y, sp.pos[j] + sp.match[j].length - 1);
                            cond = e >= 0 ? span.slice(sp.pos[j], e) : span.slice(sp.pos[j]);
                        }
                        if (upperBound(cond, v)) guarded = true;
                    }
                }
                if (!guarded) {
                    const name = allocs.hm[i].replace(/\s*\($/, "");
                    hitFn(f.open + p, `${name} sized by ${v} read from input with no bound check against the bytes left`);
                    break;
                }
            }
        }
    }
}

const RE_F17_LIST = /^\s*(export\s+)?[A-Za-z_][A-Za-z0-9_]*=["'(]|(^|[^A-Za-z0-9_])case($|[^A-Za-z0-9_])([^\n]*[^A-Za-z0-9_\n])?in\s+[A-Za-z0-9_-]+(\|[A-Za-z0-9_-]+){4,}|(^|[^A-Za-z0-9_])for\s+[A-Za-z0-9_]+\s+in\s+\S+(\s+\S+){9,}/;

function r_F17() {
    const rl = needRL();
    const isTsv = fctx.path.endsWith(".tsv");
    for (let i = 0; i < rl.n; i++) {
        const line = rl.lines[i];
        if (u16len(line) <= 400) continue;
        if (isTsv || RE_F17_LIST.test(line)) hitR(rl.starts[i]);
    }
}

const RE_F18_MARK = /^(<<<<<<<|>>>>>>>) \S[^\n]*$/;

function r_F18() {
    const rl = needRL();
    for (let i = 0; i < rl.n; i++) {
        const line = rl.lines[i].replace(/\r$/, "");
        if (line === "=======" || RE_F18_MARK.test(line)) hitR(rl.starts[i]);
    }
}

// ---- A34..A37: path-shaped bug classes ----
const RE_FR_BRACE = /[{}]/g;

function frBlkEnd(s, from) {
    let d = 0;
    RE_FR_BRACE.lastIndex = from;
    let m;
    while ((m = RE_FR_BRACE.exec(s)) !== null) {
        if (s.charCodeAt(m.index) === 123) d++; // '{'
        else if (d-- === 0) return m.index; // '}'
    }
    return s.length;
}

function frDepth(s, upto) {
    let d = 0;
    const lim = upto < s.length ? upto : s.length;
    RE_FR_BRACE.lastIndex = 0;
    let m;
    while ((m = RE_FR_BRACE.exec(s)) !== null && m.index < lim) {
        if (s.charCodeAt(m.index) === 123) d++;
        else d--;
    }
    return d;
}

function frFind(s, needle, from) {
    const n = needle.length;
    let pos = from;
    while (true) {
        const k = s.indexOf(needle, pos);
        if (k === -1) return -1;
        const a = k > 0 ? s[k - 1] : "";
        const b = ch(s, k + n);
        if (!inSet(a, WORD_STR + ">.") && !inSet(b, WORD_STR)) return k;
        pos = k + 1;
    }
}

const RE_FR_STOPS = /(^|[;{}])[ \t\r\n]*(return|goto|break|continue)[^A-Za-z0-9_]/g;

function frStops(pre) {
    RE_FR_STOPS.lastIndex = 0;
    let m;
    while ((m = RE_FR_STOPS.exec(pre)) !== null) {
        if (frDepth(pre, m.index + 1) === 0) return true;
        RE_FR_STOPS.lastIndex = m.index + 1;
    }
    return false;
}

const RE_FR_LABEL = /(^|[;{}])[ \t\r\n]*([A-Za-z_][A-Za-z0-9_]*)[ \t]*:[^:]/g;

function frCutLabel(s) {
    RE_FR_LABEL.lastIndex = 0;
    let m;
    while ((m = RE_FR_LABEL.exec(s)) !== null) {
        if (m[2] === "case" || m[2] === "default") {
            RE_FR_LABEL.lastIndex = m.index + 1;
            continue;
        }
        return s.slice(0, m.index);
    }
    return s;
}

const RE_FR_PATH = /^[A-Za-z_][A-Za-z0-9_]*(\[[^\]\[]*\]|->[A-Za-z_][A-Za-z0-9_]*|\.[A-Za-z_][A-Za-z0-9_]*)*$/;

function frNextFree(body, off) {
    const blen = body.length;
    let pos = off;
    while (pos < blen) {
        const k = body.indexOf("free", pos);
        if (k === -1) return null;
        pos = k + 4;
        let start = k;
        let isJs = false;
        if (k >= 3 && body.charCodeAt(k - 1) === 95 && body.charCodeAt(k - 2) === 115 && body.charCodeAt(k - 3) === 106) { // js_
            start = k - 3;
            isJs = true;
        } else if (k >= 4 && body.charCodeAt(k - 1) === 95 && body.charCodeAt(k - 2) === 110 && body.charCodeAt(k - 3) === 121 && body.charCodeAt(k - 4) === 100) { // dyn_
            start = k - 4;
        }
        let end = k + 4;
        if (isJs && end + 3 <= blen && body.charCodeAt(end) === 95 && body.charCodeAt(end + 1) === 114 && body.charCodeAt(end + 2) === 116) { // _rt
            end += 3;
        }
        if (start > 0 && isWordCode(body.charCodeAt(start - 1))) continue;
        // Must be followed by [ \t]*\(
        let paren = end;
        while (paren < blen && (body.charCodeAt(paren) === 32 || body.charCodeAt(paren) === 9)) paren++;
        if (paren >= blen || body.charCodeAt(paren) !== 40) continue; // '('
        // Must be preceded by (^|[;{}])[ \t\r\n]*
        let prev = start - 1;
        while (prev >= 0 && isWsCode(body.charCodeAt(prev))) prev--;
        if (prev >= 0) {
            const pc_ = body.charCodeAt(prev);
            if (pc_ !== 59 && pc_ !== 123 && pc_ !== 125) continue;
        }
        pos = paren + 1;
        const close = parenEnd(body, paren);
        if (close === -1) continue;
        const parts = body.slice(paren + 1, close).split(",");
        const ptr = trim(parts[parts.length - 1]);
        if (!RE_FR_PATH.test(ptr)) continue;
        const sm = /^[ \t\r\n]*;/.exec(body.slice(close + 1, close + 13));
        if (!sm) continue;
        const e = close + sm[0].length;
        return { paren, ptr, e, next: e };
    }
    return null;
}

const RE_A34_DBL = /(free|js_free|js_free_rt|dyn_free)[ \t]*\([ \t]*([A-Za-z_][A-Za-z0-9_>.-]*,[ \t]*)?$/;

function r_A34() {
    const fns = needFns();
    for (let fi = 0; fi < fns.length; fi++) {
        const f = fns[fi];
        const body = fnBody(f);
        if (body.indexOf("free") === -1) continue;
        let off = 0;
        let fr;
        while ((fr = frNextFree(body, off)) !== null) {
            off = fr.next;
            let region = body.slice(fr.e + 1, fr.e + 20001);
            region = region.slice(0, frBlkEnd(region, 0));
            if (region.indexOf(fr.ptr) === -1) continue;
            region = frCutLabel(region);
            const k = frFind(region, fr.ptr, 0);
            if (k === -1) continue;
            const after = region.slice(k + fr.ptr.length, k + fr.ptr.length + 12);
            const pre = region.slice(0, k);
            if (/^[ \t]*=[^=]/.test(after) || /&[ \t]*$/.test(pre) || frStops(pre)) continue;
            const note = RE_A34_DBL.test(pre) ? "freed twice: " : "used after free: ";
            hitFn(f.open + fr.e + 1 + k, note + fr.ptr);
        }
    }
}

const RE_A35_ALLOC = /([A-Za-z_][A-Za-z0-9_]*(?:(?:->|\.)[A-Za-z_][A-Za-z0-9_]*|\[[^\]\[]*\])*)[ \t]*=[ \t]*(?:\([A-Za-z_][A-Za-z0-9_ *]*\)[ \t]*)?(?:strdup|strndup|malloc|calloc|realloc|js_malloc|js_mallocz|js_strndup|js_strdup|js_realloc|dyn_[a-z0-9_]*alloc|dyn_[a-z0-9_]*dup)[ \t]*\(/;
const RE_A35_EXIT = /(^|[^A-Za-z0-9_])(return|goto)[^A-Za-z0-9_]/;

function r_A35() {
    if (fctx.raw.indexOf("alloc") === -1 && fctx.raw.indexOf("dup") === -1) return;
    const fns = needFns();
    for (let fi = 0; fi < fns.length; fi++) {
        const f = fns[fi];
        const body = fnBody(f);
        if (body.indexOf("free") === -1 || (body.indexOf("alloc") === -1 && body.indexOf("dup") === -1)) continue;
        let off = 0;
        let fr;
        while ((fr = frNextFree(body, off)) !== null) {
            off = fr.next;
            if (fr.ptr.indexOf("->") === -1 && fr.ptr.indexOf("[") === -1) continue;
            let region = body.slice(fr.e + 1, fr.e + 20001);
            region = region.slice(0, frBlkEnd(region, 0));
            if (region.indexOf("alloc") === -1 && region.indexOf("dup") === -1) continue;
            region = frCutLabel(region);
            const am = RE_A35_ALLOC.exec(region);
            if (!am) continue;
            const q = am.index;
            const V = trim(am[1]);
            if (V === fr.ptr) continue;
            const pre = region.slice(0, q);
            if (frStops(pre)) continue;
            let c = frFind(pre, fr.ptr, 0);
            if (c !== -1 && /^[ \t]*=[^=]/.test(pre.slice(c + fr.ptr.length))) continue;
            const semi = region.indexOf(";", q);
            if (semi === -1) continue;
            const tail = region.slice(semi + 1, semi + 401);
            const ifm = /^[ \t\r\n]*if[ \t]*\(/.exec(tail);
            if (!ifm) continue;
            const ip = ifm[0].length - 1;
            const cl = parenEnd(tail, ip);
            if (cl === -1) continue;
            const cond = tail.slice(ip + 1, cl).replace(/[ \t\r\n]/g, "");
            if (cond !== "!" + V && cond !== V + "==NULL" && cond !== V + "==0" && cond !== "NULL==" + V) continue;
            let blk = tail.slice(cl + 1, cl + 301);
            const bm = /^[ \t\r\n]*\{/.exec(blk);
            if (bm) blk = blk.slice(0, frBlkEnd(blk, bm[0].length) + 1);
            else {
                const se = blk.indexOf(";");
                blk = se !== -1 ? blk.slice(0, se + 1) : blk;
            }
            if (!RE_A35_EXIT.test(blk)) continue;
            c = frFind(blk, fr.ptr, 0);
            if (c !== -1 && /^[ \t]*=[^=]/.test(blk.slice(c + fr.ptr.length))) continue;
            hitFn(f.open + fr.paren, `frees ${fr.ptr} before ${V} is allocated; the failure return leaves it dangling`);
        }
    }
}

const RE_A36_AMP_NAME = /&[ \t]*([A-Za-z_][A-Za-z0-9_]*)/g;
const RE_A36_DECL_HEAD = /^(?:const[ \t]+|struct[ \t]+|unsigned[ \t]+)*[A-Za-z_][A-Za-z0-9_]*[ \t*]+$/;
const RE_A36_SKIP = /^(return|goto|else|case|typedef|extern|static_assert)[ \t]/;
const RE_A36_SCALAR = /(^|[^A-Za-z0-9_])(size_t|ssize_t|int|unsigned|long|short|char|double|float|bool|_Bool|u?int[0-9]*_t|off_t|uintptr_t)([^A-Za-z0-9_]|$)/;
const RE_A36_ASSIGN = /^[ \t\r\n]*(?:const[ \t]+|struct[ \t]+|unsigned[ \t]+)*(?:[A-Za-z_][A-Za-z0-9_]*[ \t]*\*+[ \t]*|[A-Za-z_][A-Za-z0-9_]*[ \t]+)?[A-Za-z_][A-Za-z0-9_]*[ \t]*=[^=]/;

function r_A36() {
    if (fctx.raw.indexOf("if") === -1) return;
    const fns = needFns();
    for (let fi = 0; fi < fns.length; fi++) {
        const f = fns[fi];
        const body = fnBody(f);
        if (body.indexOf("&") === -1 || body.indexOf("if") === -1) continue;
        const ampVars = new Set();
        RE_A36_AMP_NAME.lastIndex = 0;
        let am;
        while ((am = RE_A36_AMP_NAME.exec(body)) !== null) ampVars.add(am[1]);
        if (ampVars.size === 0) continue;
        const blen = body.length;
        for (const nm of ampVars) {
            if (body.indexOf("&" + nm) === -1 && body.indexOf("& " + nm) === -1) continue;
            const nlen = nm.length;
            let pos = 0;
            while (pos < blen) {
                const p = body.indexOf(nm, pos);
                if (p === -1) break;
                pos = p + nlen;
                if (p > 0 && isWordCode(body.charCodeAt(p - 1))) continue;
                let e = p + nlen;
                while (e < blen && (body.charCodeAt(e) === 32 || body.charCodeAt(e) === 9)) e++;
                if (e >= blen || body.charCodeAt(e) !== 59) continue; // must end with ';'
                const de = e;
                // Find statement start back to [;{}]
                let st0 = p - 1;
                while (st0 >= 0) {
                    const c = body.charCodeAt(st0);
                    if (c === 59 || c === 123 || c === 125) break;
                    st0--;
                }
                let ds = st0 + 1;
                while (ds < p && isWsCode(body.charCodeAt(ds))) ds++;
                if (ds >= p) continue;
                const dtype = body.slice(ds, p);
                if (!RE_A36_DECL_HEAD.test(dtype)) continue;
                const dm = body.slice(ds, p + nlen);
                if (RE_A36_SKIP.test(dm)) continue;
                if (dtype.indexOf("*") === -1 && !RE_A36_SCALAR.test(dtype)) continue;
                let rest = body.slice(de + 1, de + 20001);
                let roff = de + 1;
                const k1 = frFind(rest, nm, 0);
                if (k1 === -1) continue;
                const pre1 = rest.slice(0, k1);
                if (!/&[ \t]*$/.test(pre1)) continue;
                const stm = /[;{}][^;{}]*$/.exec(pre1);
                if (!stm) continue;
                const st = stm[0].slice(1);
                const ss = stm.index;
                let fail = false;
                let bs = 0;
                const ifm1 = /^[ \t\r\n]*if[ \t]*\(/.exec(st);
                if (ifm1) {
                    const ip = ss + ifm1[0].length;
                    const cl = parenEnd(rest, ip);
                    if (cl === -1) continue;
                    const cond = rest.slice(ip + 1, cl).replace(/[ \t\r\n]/g, "");
                    fail = /\)(<0|<=0|!=0|==-1|==NULL)$/.test(cond);
                    bs = cl + 1;
                } else {
                    if (!RE_A36_ASSIGN.test(st)) continue;
                    let V = st.replace(/^[ \t\r\n]*/, "").replace(/[ \t]*=.*$/, "");
                    const vm = /[A-Za-z_][A-Za-z0-9_]*$/.exec(V);
                    if (!vm) continue;
                    V = vm[0];
                    const k = rest.indexOf(";", k1);
                    if (k === -1) continue;
                    const tail = rest.slice(k + 1, k + 401);
                    const ifm2 = /^[ \t\r\n]*if[ \t]*\(/.exec(tail);
                    if (!ifm2) continue;
                    const ip = ifm2[0].length - 1;
                    const cl = parenEnd(tail, ip);
                    if (cl === -1) continue;
                    const cond = tail.slice(ip + 1, cl).replace(/[ \t\r\n]/g, "");
                    const ptrV = new RegExp(`\\*[ \\t]*${ereEsc(V)}[ \\t]*[=;,)]`).test(body);
                    fail = ptrV
                        ? (cond === "!" + V || cond === V + "==NULL")
                        : (cond === V + "<0" || cond === V + "!=0" || cond === V + "==-1" || cond === V + "<=0");
                    roff = roff + k + 1;
                    rest = tail;
                    bs = cl + 1;
                }
                if (!fail) continue;
                let blk = rest.slice(bs, bs + 4000);
                const bm = /^[ \t\r\n]*\{/.exec(blk);
                if (bm) blk = blk.slice(0, frBlkEnd(blk, bm[0].length) + 1);
                else {
                    const se = blk.indexOf(";");
                    blk = se !== -1 ? blk.slice(0, se + 1) : blk;
                }
                let c = frFind(blk, nm, 0);
                while (c !== -1 && /&[ \t]*$/.test(blk.slice(0, c))) c = frFind(blk, nm, c + 1);
                if (c === -1 || /^[ \t]*=[^=]/.test(blk.slice(c + nm.length))) continue;
                hitFn(f.open + roff + bs + c, `out-parameter ${nm} is read on the failure path of the call that fills it, and it was declared without a value`);
            }
        }
    }
}

const RE_A37_BENIGN_PRE = /(fcntl|ioctl|setsockopt|getsockopt|bind|listen|connect|fstat|lseek|read|write|pread|pwrite|ftruncate|fsync|fdatasync|fchmod|fchown|flock|posix_fadvise|getsockname|getpeername|shutdown|recv|send|poll)[ \t]*\([ \t]*$/;
const RE_A37_OPEN = /(^|[;{}(])[ \t\r\n]*(?:int[ \t]+)?([A-Za-z_][A-Za-z0-9_]*)[ \t]*=[ \t]*(?:open|openat|socket|accept|accept4|dup|epoll_create1?|eventfd|timerfd_create|mkstemp|kqueue)[ \t]*\(/g;

function a37Benign(s, k, n) {
    const pre = s.slice(Math.max(0, k - 60), k);
    const post = s.slice(k + n, k + n + 8);
    if (RE_A37_BENIGN_PRE.test(pre)) return true;
    if (/^[ \t]*(<|>|==|!=)/.test(post) || (/(!|(if|while)[ \t]*\()[ \t]*$/.test(pre) && /^[ \t]*\)/.test(post))) return true;
    return false;
}

function a37Guarded(prefix, V) {
    let d = 0;
    for (let i = prefix.length - 1; i >= 0; i--) {
        const c = prefix[i];
        if (c === "}") d++;
        else if (c === "{") {
            if (d-- > 0) continue;
            let hdr = prefix.slice(0, i);
            const sm = /[;{}][^;{}]*$/.exec(hdr);
            if (sm) hdr = sm[0].slice(1);
            if (/^[ \t\r\n]*if[ \t]*\(/.test(hdr) && frFind(hdr, V, 0) !== -1) return true;
            d = 0;
        }
    }
    const sm = /[;{}][^;{}]*$/.exec(prefix);
    const hdr = sm ? sm[0].slice(1) : prefix;
    return /^[ \t\r\n]*if[ \t]*\(/.test(hdr) && frFind(hdr, V, 0) !== -1;
}

const MM_A37_NAMES = [
    "open", "openat", "socket", "accept", "accept4", "dup",
    "epoll_create", "epoll_create1", "eventfd", "timerfd_create", "mkstemp", "kqueue",
];
const MM_A37 = new MultiMatcher(MM_A37_NAMES);

function r_A37() {
    if (!MM_A37.test(fctx.raw)) return;
    const fns = needFns();
    for (let fi = 0; fi < fns.length; fi++) {
        const f = fns[fi];
        const body = fnBody(f);
        if (!MM_A37.test(body)) continue;
        const hits = MM_A37.allIn(body);
        const blen = body.length;
        for (let hi = 0; hi < hits.length; hi++) {
            const at = hits[hi].at;
            const end = at + MM_A37_NAMES[hits[hi].index].length;
            if (at > 0 && isWordCode(body.charCodeAt(at - 1))) continue;
            if (end < blen && isWordCode(body.charCodeAt(end))) continue;
            let paren = end;
            while (paren < blen && (body.charCodeAt(paren) === 32 || body.charCodeAt(paren) === 9)) paren++;
            if (paren >= blen || body.charCodeAt(paren) !== 40) continue; // '('
            // Walk back: [ \t]*=[ \t]*V
            let k = at - 1;
            while (k >= 0 && (body.charCodeAt(k) === 32 || body.charCodeAt(k) === 9)) k--;
            if (k < 0 || body.charCodeAt(k) !== 61) continue; // '='
            k--;
            while (k >= 0 && (body.charCodeAt(k) === 32 || body.charCodeAt(k) === 9)) k--;
            const vEnd = k + 1;
            while (k >= 0 && isWordCode(body.charCodeAt(k))) k--;
            const vStart = k + 1;
            if (vStart >= vEnd) continue;
            const vc0 = body.charCodeAt(vStart);
            if (vc0 >= 48 && vc0 <= 57) continue;
            const V = body.slice(vStart, vEnd);
            if (V === "int" || V === "return") continue;
            // Optional "int[ \t]+" before V
            let k2 = k;
            if (k2 >= 0 && (body.charCodeAt(k2) === 32 || body.charCodeAt(k2) === 9)) {
                while (k2 >= 0 && (body.charCodeAt(k2) === 32 || body.charCodeAt(k2) === 9)) k2--;
                if (k2 >= 2 && body.charCodeAt(k2) === 116 && body.charCodeAt(k2 - 1) === 110 && body.charCodeAt(k2 - 2) === 105 &&
                    (k2 === 2 || !isWordCode(body.charCodeAt(k2 - 3)))) {
                    k = k2 - 3;
                }
            }
            while (k >= 0 && isWsCode(body.charCodeAt(k))) k--;
            if (k >= 0) {
                const c = body.charCodeAt(k);
                if (c !== 59 && c !== 123 && c !== 125 && c !== 40) continue; // ; { } (
            }
            const base = paren + 1;
            const t = body.indexOf(";", base);
            if (t === -1) continue;
            const region = body.slice(t + 1, t + 20001);
            let stop = region.length;
            let p = 0;
            let fk;
            while ((fk = frFind(region, V, p)) !== -1) {
                p = fk + 1;
                if (!a37Benign(region, fk, V.length)) { stop = fk; break; }
            }
            const pre = region.slice(0, stop);
            p = 0;
            let rpos;
            while ((rpos = frFind(pre, "return", p)) !== -1) {
                p = rpos + 1;
                if (a37Guarded(pre.slice(0, rpos), V)) continue;
                const se = region.indexOf(";", rpos);
                const rs = se !== -1 ? region.slice(rpos, se + 1) : region.slice(rpos);
                if (frFind(rs, V, 0) !== -1) continue;
                hitFn(f.open + t + 1 + rpos, `returns without closing fd ${V}`);
                break;
            }
        }
    }
}

// ---- A38/A39: consuming JSValue setters ----
const CV_BASE_ENTRIES = [
    ["JS_DefinePropertyValue", [4]],
    ["JS_DefinePropertyValueStr", [4]],
    ["JS_DefinePropertyValueUint32", [4]],
    ["JS_DefinePropertyValueInt64", [4]],
    ["JS_DefinePropertyValueValue", [3, 4]],
    ["JS_DefinePropertyGetSet", [4, 5]],
    ["JS_SetProperty", [4]],
    ["JS_SetPropertyStr", [4]],
    ["JS_SetPropertyUint32", [4]],
    ["JS_SetPropertyInt64", [4]],
    ["JS_SetPropertyValue", [3, 4]],
    ["JS_SetPropertyInternal", [4]],
    ["JS_SetModuleExport", [4]],
    ["JS_Throw", [2]],
    ["add_fast_array_element", [3]],
    ["yml_kv_add", [4]],
    ["xml_collapse_add", [5]],
    ["fx_pairs_add", [3, 4]],
    ["pty_resolved", [2]],
];

const RE_CV_CALL = /([A-Za-z_][A-Za-z0-9_]*)[ \t\r\n]*\(/g;
const RE_CV_ARG = /^[A-Za-z_][A-Za-z0-9_]*(\[[^\]]*\]|->[A-Za-z_][A-Za-z0-9_]*|\.[A-Za-z_][A-Za-z0-9_]*)*$/;
const RE_CV_CONST = /^(JS_UNDEFINED|JS_NULL|JS_TRUE|JS_FALSE|JS_EXCEPTION|JS_UNINITIALIZED)$/;
const RE_CV_PARAM = /^[ \t\r\n]*JSValue[ \t\r\n]+([A-Za-z_][A-Za-z0-9_]*)[ \t\r\n]*$/;
const RE_CV_INERT = /^(JS_NewInt32|JS_NewBool|JS_NewUint32|JS_NewInt64|JS_NewFloat64|__JS_NewFloat64|JS_UNDEFINED|JS_NULL|JS_TRUE|JS_FALSE)[^A-Za-z0-9_]/;

function cvSplit(s, p) {
    const args = [];
    let d = 0;
    let cur = "";
    for (let i = p; i < s.length; i++) {
        const c = s[i];
        if (c === "(" || c === "[" || c === "{") { if (++d === 1) continue; }
        else if (c === ")" || c === "]" || c === "}") {
            if (--d === 0) {
                args.push(trim(cur));
                return { args, end: i };
            }
        } else if (c === "," && d === 1) {
            args.push(trim(cur));
            cur = "";
            continue;
        }
        cur += c;
    }
    return null;
}

const CV_BASE_NAMES = CV_BASE_ENTRIES.map((e) => e[0]);
const CV_BASE_IDXS = CV_BASE_ENTRIES.map((e) => e[1]);
const MM_CV_BASE = new MultiMatcher(CV_BASE_NAMES);

function cvCalls(body, names, idxsList, mm) {
    if (!mm.test(body)) return [];
    const hits = mm.allIn(body);
    const out = [];
    const blen = body.length;
    for (let h = 0; h < hits.length; h++) {
        const idx = hits[h].index;
        const p = hits[h].at;
        const name = names[idx];
        const end = p + name.length;
        if (p > 0 && isWordCode(body.charCodeAt(p - 1))) continue;
        if (end < blen && isWordCode(body.charCodeAt(end))) continue;
        let k = end;
        while (k < blen) {
            const c = body.charCodeAt(k);
            if (c === 32 || c === 9 || c === 10 || c === 13) k++;
            else break;
        }
        if (k >= blen || body.charCodeAt(k) !== 40) continue; // '('
        const sp = cvSplit(body, k);
        if (!sp) continue;
        const idxs = idxsList[idx];
        for (let j = 0; j < idxs.length; j++) {
            const arg = sp.args[idxs[j] - 1];
            if (!arg || !RE_CV_ARG.test(arg) || RE_CV_CONST.test(arg)) continue;
            out.push({ pos: p, arg, end: sp.end });
        }
    }
    return out;
}

function needCvInfo(fns) {
    if (fctx.cvInfo) return fctx.cvInfo;
    const cvT = new Map(CV_BASE_ENTRIES);
    let names = CV_BASE_NAMES;
    let idxsList = CV_BASE_IDXS;
    let mm = MM_CV_BASE;
    for (let r = 0; r < 3; r++) {
        let grew = false;
        for (let fi = 0; fi < fns.length; fi++) {
            const f = fns[fi];
            if (cvT.has(f.name) || f.params.indexOf("JSValue") === -1) continue;
            const params = f.params.split(",");
            let calls = null;
            const have = [];
            for (let k = 0; k < params.length; k++) {
                const pm = RE_CV_PARAM.exec(params[k]);
                if (!pm) continue;
                const v = pm[1];
                if (calls === null) calls = cvCalls(fnBody(f), names, idxsList, mm);
                for (let j = 0; j < calls.length; j++) {
                    if (calls[j].arg === v) { have.push(k + 1); break; }
                }
            }
            if (have.length) {
                cvT.set(f.name, have);
                if (names === CV_BASE_NAMES) {
                    names = CV_BASE_NAMES.slice();
                    idxsList = CV_BASE_IDXS.slice();
                }
                names.push(f.name);
                idxsList.push(have);
                grew = true;
            }
        }
        if (!grew) break;
        mm = new MultiMatcher(names);
    }
    const callsByFn = new Array(fns.length);
    for (let fi = 0; fi < fns.length; fi++) {
        callsByFn[fi] = cvCalls(fnBody(fns[fi]), names, idxsList, mm);
    }
    fctx.cvInfo = { cvT, callsByFn };
    return fctx.cvInfo;
}

function cvStmt(s, p) {
    let d = 0;
    for (let i = p - 1; i >= 0; i--) {
        const c = s[i];
        if (c === ")") d++;
        else if (c === "(") d--;
        else if (d <= 0 && (c === ";" || c === "{" || c === "}")) return i + 1;
    }
    return 0;
}

function cvUncond(pre) {
    while (true) {
        const s = pre.replace(/^[ \t\r\n]*(else[ \t\r\n]+)?/, "");
        if (!/^(if|while|switch)[ \t\r\n]*\(/.test(s)) return pre;
        const e = parenEnd(s, s.indexOf("("));
        if (e === -1) return pre;
        pre = s.slice(e + 1);
    }
}

function cvGuards(pre) {
    const s = pre.replace(/[ \t\r\n]+/g, " ");
    const cur = [""];
    const op = [""];
    const q = [0];
    let d = 0;
    for (let i = 0; i < s.length; i++) {
        const c = s[i];
        const c2 = s.slice(i, i + 2);
        if (c === "(" || c === "[") { d++; cur[d] = ""; op[d] = ""; q[d] = 0; continue; }
        if (c === ")" || c === "]") {
            if (d > 0) {
                d--;
                cur[d] = (cur[d] || "") + "(" + cur[d + 1] + ")";
            }
            continue;
        }
        if (c2 === "||" || c2 === "&&") { op[d] += cur[d] + "\t" + c2 + "\n"; cur[d] = ""; i++; continue; }
        if (c === "?") { op[d] += cur[d] + "\t?\n"; cur[d] = ""; q[d]++; continue; }
        if (c === ":") {
            if (q[d] > 0) q[d]--;
            else op[d] = "";
            cur[d] = "";
            continue;
        }
        if (c === "," || (c === "=" && s[i + 1] !== "=" && !/[<>!=]/.test(pc(s, i)))) { op[d] = ""; cur[d] = ""; continue; }
        cur[d] += c;
    }
    let out = "";
    for (let lv = 0; lv <= d; lv++) out += op[lv];
    return out;
}

function cvSelfOnly(g, v) {
    const lines = g.split("\n");
    for (let k = 0; k < lines.length - 1; k++) {
        const [rawX, op] = lines[k].split("\t");
        const x = rawX.replace(/ /g, "").replace(/^(return|if\(|else)+/, "").replace(/^\(+/, "");
        if (op === "||" && (x === `JS_IsException(${v})` || x === `JS_IsUndefined(${v})`)) continue;
        if (op === "&&" && (x === `!JS_IsException(${v})` || x === `!JS_IsUndefined(${v})`)) continue;
        if (op === "?" && (x === `JS_IsException(${v})` || x === v)) continue;
        return false;
    }
    return true;
}

function cvInert(body, v) {
    const re = new RegExp(`(^|[^A-Za-z0-9_.>])${ereEsc(v)}[ \\t\\r\\n]*=[^=]`, "g");
    let seen = false;
    let m;
    while ((m = re.exec(body)) !== null) {
        const pos = m.index + m[0].length - 1;
        re.lastIndex = pos;
        const rhs = body.slice(pos, pos + 200).replace(/^[ \t\r\n]*/, "");
        if (!RE_CV_INERT.test(rhs)) return false;
        seen = true;
    }
    return seen;
}

function cvFreesRe(v, global) {
    return new RegExp(`JS_FreeValue(RT)?\\([^,;]+,[ \\t]*${ereEsc(v)}[ \\t]*\\)`, global ? "g" : "");
}

function cvTells(cond, v) {
    const t = cond
        .replace(new RegExp(ereEsc(v), "g"), "")
        .replace(/JS_Is(Exception|Undefined)/g, "")
        .replace(/(^|[^A-Za-z0-9_])(if|else|ctx)($|[^A-Za-z0-9_])/g, " ");
    return /[A-Za-z_]/.test(t);
}

function cvGuarded(s, q, v) {
    let b = cvStmt(s, q);
    let h = s.slice(b, q);
    if (/(^|[^A-Za-z0-9_])(if|else)([^A-Za-z0-9_]|$)/.test(h)) return /else/.test(h) || cvTells(h, v);
    let d = 0;
    let i;
    for (i = q - 1; i > 0; i--) {
        const c = s[i];
        if (c === "}") d++;
        else if (c === "{") { if (!d) break; d--; }
    }
    if (i <= 0) return false;
    b = cvStmt(s, i);
    h = s.slice(b, i);
    return /(^|[^A-Za-z0-9_])(if|else)([^A-Za-z0-9_]|$)/.test(h) && (/else/.test(h) || cvTells(h, v));
}

function cvCondFree(s, v) {
    if (!s) return false;
    const re = cvFreesRe(v, true);
    let m;
    while ((m = re.exec(s)) !== null) {
        if (cvGuarded(s, m.index, v)) return true;
    }
    return false;
}

function cvBranches(body, s) {
    const st = body.slice(s);
    const ifm = /^[ \t\r\n]*(else[ \t\r\n]+)?if[ \t\r\n]*\(/.exec(st);
    if (!ifm) return null;
    const c = parenEnd(st, ifm[0].length - 1);
    if (c === -1) return null;
    let j = c + 1;
    while (j < st.length && /[ \t\r\n]/.test(st[j])) j++;
    let e;
    if (st[j] === "{") {
        e = braceEnd(st, j);
    } else {
        const se = st.indexOf(";", j);
        e = se !== -1 ? se : -1;
    }
    if (e === -1) return null;
    const thenPart = st.slice(j, e + 1);
    let elsePart = "";
    const rest = st.slice(e + 1);
    const em = /^[ \t\r\n]*else[ \t\r\n]*/.exec(rest);
    if (em) {
        const er = rest.slice(em[0].length);
        const ee = er[0] === "{" ? braceEnd(er, 0) : er.indexOf(";");
        if (ee !== -1) elsePart = er.slice(0, ee + 1);
    }
    let tailPart = "";
    const gm = /goto[ \t]+([A-Za-z_0-9]+)/.exec(thenPart);
    if (gm) {
        const lm = new RegExp(`\\n[ \\t]*${ereEsc(gm[1])}[ \\t]*:`).exec(body);
        if (lm) tailPart = body.slice(lm.index);
    }
    return { thenPart, elsePart, tailPart };
}

function cvLastSet(head, v) {
    const vl = v.length;
    const hlen = head.length;
    let pos = hlen;
    while (pos > 0) {
        const p = head.lastIndexOf(v, pos - 1);
        if (p === -1) return -1;
        pos = p;
        if (p > 0) {
            const pc_ = head.charCodeAt(p - 1);
            if (isWordCode(pc_) || pc_ === 46 || pc_ === 62) continue; // word, '.', '>'
        }
        let k = p + vl;
        while (k < hlen) {
            const c = head.charCodeAt(k);
            if (c === 32 || c === 9 || c === 10 || c === 13) k++;
            else break;
        }
        if (k < hlen && head.charCodeAt(k) === 61 && (k + 1 >= hlen || head.charCodeAt(k + 1) !== 61)) {
            return p > 0 ? p - 1 : 0;
        }
    }
    return -1;
}

const RE_A38_IF = /(^|[^A-Za-z0-9_])if[ \t\r\n]*\(/g;

function r_A38() {
    const fns = needFns();
    const { callsByFn } = needCvInfo(fns);
    for (let fi = 0; fi < fns.length; fi++) {
        const calls = callsByFn[fi];
        if (!calls.length) continue;
        const f = fns[fi];
        const body = fnBody(f);
        for (let j = 0; j < calls.length; j++) {
            const v = calls[j].arg;
            const p = calls[j].pos;
            const s = cvStmt(body, p);
            const pre = cvUncond(body.slice(s, p));
            const g = cvGuards(pre);
            if (g !== "") {
                if (cvSelfOnly(g, v) || cvInert(body, v)) continue;
                const stmt = body.slice(s, calls[j].end + 201);
                if (g.indexOf("\t?") !== -1 && new RegExp(`\\)[ \\t\\r\\n]*:[^;]*[ ,(]${ereEsc(v)}[ \\t\\r\\n]*[,);]|\\?[^;]*:[ \\t\\r\\n]*${ereEsc(v)}[ \\t\\r\\n]*;`).test(stmt)) continue;
                const br = cvBranches(body, s);
                if (br && (cvCondFree(br.thenPart, v) || cvCondFree(br.elsePart, v))) continue;
                hitFn(f.open + p, `${v} leaks when an earlier operand skips this call`);
                continue;
            }
            if (calls.length <= 1 || cvInert(body, v)) continue;
            const head = body.slice(0, s);
            const last = cvLastSet(head, v);
            if (last === -1) continue;
            const e = head.indexOf(";", last);
            if (e === -1) continue;
            let anyBetween = false;
            for (let m = 0; m < calls.length; m++) {
                if (calls[m].pos > e && calls[m].pos < s) { anyBetween = true; break; }
            }
            if (!anyBetween) continue;
            const region = head.slice(e + 1);
            RE_A38_IF.lastIndex = 0;
            let im;
            while ((im = RE_A38_IF.exec(region)) !== null) {
                const q = im.index;
                const o = q + im[0].length - 1;
                RE_A38_IF.lastIndex = o + 1;
                const c = parenEnd(region, o);
                if (c === -1) break;
                const cond = region.slice(o, c + 1);
                let k = c + 1;
                while (k < region.length && /[ \t\r\n]/.test(region[k])) k++;
                const blkEnd = region[k] === "{" ? braceEnd(region, k) : region.indexOf(";", k);
                const blk = blkEnd !== -1 ? region.slice(k, blkEnd + 1) : region.slice(k);
                if (!/(^|[^A-Za-z0-9_])(return|goto)([^A-Za-z0-9_]|$)/.test(blk) || frFind(blk, v, 0) !== -1 || frFind(cond, v, 0) !== -1) continue;
                let n = region.slice(0, q + 1);
                while (/\{[^{}]*\}/.test(n)) n = n.replace(/\{[^{}]*\}/, "");
                if (cvFreesRe(v, false).test(n)) continue;
                let hasCallInCond = false;
                for (let m = 0; m < calls.length; m++) {
                    if (calls[m].pos > e + o && calls[m].pos < e + 1 + c) { hasCallInCond = true; break; }
                }
                if (!hasCallInCond) continue;
                const gm = /goto[ \t]+([A-Za-z_0-9]+)/.exec(blk);
                if (gm) {
                    const lm = new RegExp(`\\n[ \\t]*${ereEsc(gm[1])}[ \\t]*:`).exec(body);
                    if (lm && cvFreesRe(v, false).test(body.slice(lm.index))) continue;
                }
                hitFn(f.open + e + 1 + q, `${v} leaks on this exit, before the call that takes it`);
                break;
            }
        }
    }
}

function r_A39() {
    const fns = needFns();
    const { callsByFn } = needCvInfo(fns);
    for (let fi = 0; fi < fns.length; fi++) {
        const calls = callsByFn[fi];
        if (!calls.length) continue;
        const f = fns[fi];
        const body = fnBody(f);
        for (let j = 0; j < calls.length; j++) {
            const v = calls[j].arg;
            const p = calls[j].pos;
            const s = cvStmt(body, p);
            const br = cvBranches(body, s);
            if (!br) continue;
            const openInStmt = body.indexOf("(", s);
            if (openInStmt === -1) continue;
            const closeInStmt = parenEnd(body, openInStmt);
            if (closeInStmt === -1 || p > closeInStmt) continue;
            const head = body.slice(0, s);
            const last = cvLastSet(head, v);
            if (last !== -1 && new RegExp(`=[ \\t\\r\\n]*JS_DupValue\\([^,;]+,[ \\t]*${ereEsc(v)}[ \\t]*\\)`).test(head.slice(last, last + 200))) continue;
            const idxm = /\[[^\]]*([A-Za-z_][A-Za-z0-9_]*)/.exec(v);
            if (idxm) {
                const idx = idxm[1];
                if (new RegExp(`(^|[^A-Za-z0-9_])(${ereEsc(idx)}[ \\t]*(\\+\\+|--|[-+]?=[^=])|(\\+\\+|--)${ereEsc(idx)})`).test(br.thenPart)) continue;
            }
            const assignRe = new RegExp(`(^|[^A-Za-z0-9_.>])${ereEsc(v)}[ \\t\\r\\n]*=[^=]`);
            const freeRe = cvFreesRe(v, false);
            for (let i = 0; i < 2; i++) {
                const part = i === 0 ? br.thenPart : br.tailPart;
                if (i === 1 && assignRe.test(br.thenPart)) continue;
                const fm = freeRe.exec(part);
                if (!fm) continue;
                const q = fm.index;
                if (assignRe.test(part.slice(0, q + 1)) || cvGuarded(part, q, v)) continue;
                hitFn(f.open + p, `${v} is freed again after this call already took it`);
                break;
            }
        }
    }
}

export const RULE_FNS = {
    A01: r_A01, A02: r_A02, A03: r_A03, A07: r_A07, A09: r_A09,
    A10: r_A10, A11: r_A11, A12: r_A12, A13: r_A13, A14: r_A14,
    A15: r_A15, A16: r_A16, A19: r_A19, A20: r_A20, A21: r_A21,
    A22: r_A22, A23: r_A23, A25: r_A25, A26: r_A26, A27: r_A27,
    A28: r_A28, A29: r_A29, A30: r_A30, A31: r_A31, A32: r_A32,
    A33: r_A33, A34: r_A34, A35: r_A35, A36: r_A36, A37: r_A37,
    A38: r_A38, A39: r_A39,
    C04: r_C04, C05: r_C05, C07: r_C07, C08: r_C08,
    E04: r_E04, E05: r_E05,
    F01: r_F01, F02: r_F02, F03: r_F03, F04: r_F04, F05: r_F05,
    F06: r_F06, F07: r_F07, F08: r_F08, F10: r_F10, F11: r_F11,
    F12: r_F12, F13: r_F13, F14: r_F14, F15: r_F15, F16: r_F16,
    F17: r_F17, F18: r_F18, F19: r_F19, F20: r_F20, F21: r_F21,
    F23: r_F23, F24: r_F24, F25: r_F25, F27: r_F27, F28: r_F28,
    F29: r_F29, F30: r_F30,
    G01: r_G01,
};
