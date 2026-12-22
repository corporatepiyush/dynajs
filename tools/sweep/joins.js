// library: imported by tools/sweep.js
// Cross-file static analysis joins and d.ts metrics.
import * as file from "dyna:file";
import * as posix from "dyna:posix";
import { MultiMatcher } from "dyna:matcher";
import {
    WORD_STR,
    isWordCode,
    iw,
    inSet,
    pc,
    ch,
    wb,
    trim,
    ereEsc,
    u16head,
    normSnip,
    scan,
    linesOf,
    lineAt,
    mask,
    closeParen,
    braceEnd,
    splitFns,
} from "./lib.js";
import { usesVar } from "./rules.js";

const MM_B02 = new MultiMatcher([
    "inflate", "deflate", "EVP_", "SHA", "HMAC", "PKCS5_",
    "BZ2_", "ZSTD_", "LZ4_", "Brotli", "compress", "encrypt", "decrypt",
]);
const MM_MUST = new MultiMatcher([
    "DYN_MUST_USE", "JS_ToInt32", "JS_ToInt64", "JS_ToUint32",
    "JS_ToFloat64", "JS_ToIndex", "JS_ToBigInt64", "wst_drop_exc", "dyn_exc_drop",
]);

export const jctx = {
    root: "",
    rootPfx: "",
    memMode: false,
    mem: new Map(),
    ovr: new Map(),
    files: [],
    have: new Set(),
    paths: [],
    gitFiles: [],
    haveGit: false,
    agentTree: false,
    aux: [],
    covHead: "",
    covMerges: "",
    rawCache: new Map(),
    rawCacheBytes: 0,
    codeCache: new Map(),
    fnByFile: new Map(),
    fnGlobal: null,
    sfCache: new Map(),
    jlCur: "",
    jlData: null,
    haveR18: false,
    r18Tsv: "",
    r18Rows: [],
    r18Pre: null,
    e03Pre: null,
    metricsList: [],
    mfHave: false,
    mfSync: 0,
    mfAsync: 0,
    jtime: new Map(),
    kitRxCache: new Map(),
    // Callbacks wired by drive.js
    isWanted: () => true,
    emitResult: () => {},
};

export function joinReset() {
    jctx.root = "";
    jctx.rootPfx = "";
    jctx.memMode = false;
    jctx.mem.clear();
    jctx.ovr.clear();
    jctx.files = [];
    jctx.have.clear();
    jctx.paths = [];
    jctx.gitFiles = [];
    jctx.haveGit = false;
    jctx.agentTree = false;
    jctx.aux = [];
    jctx.covHead = "";
    jctx.covMerges = "";
    jctx.rawCache.clear();
    jctx.rawCacheBytes = 0;
    jctx.codeCache.clear();
    jctx.fnByFile.clear();
    jctx.fnGlobal = null;
    jctx.sfCache.clear();
    jctx.jlCur = "";
    jctx.jlData = null;
    jctx.haveR18 = false;
    jctx.r18Tsv = "";
    jctx.r18Rows = [];
    jctx.r18Pre = null;
    jctx.e03Pre = null;
    jctx.metricsList = [];
    jctx.mfHave = false;
    jctx.mfSync = 0;
    jctx.mfAsync = 0;
    jctx.jtime.clear();
}

export function slurpSafe(p) {
    try {
        return { ok: true, text: file.readFile(p) };
    } catch {
        return { ok: false, text: "" };
    }
}

export function jraw(p) {
    if (jctx.ovr.has(p)) {
        if (!jctx.rawCache.has(p)) jctx.rawCache.set(p, slurpSafe(jctx.ovr.get(p)).text);
        return jctx.rawCache.get(p);
    }
    if (jctx.memMode) return jctx.mem.get(p) || "";
    const cached = jctx.rawCache.get(p);
    if (cached !== undefined) return cached;
    const s = slurpSafe(`${jctx.rootPfx}${p}`).text;
    if (!p.startsWith("tests/agent/") && jctx.rawCacheBytes + s.length <= 16 * 1024 * 1024) {
        jctx.rawCache.set(p, s);
        jctx.rawCacheBytes += s.length;
    }
    return s;
}

function jhas(p) {
    return jctx.have.has(p);
}

function jexists(p) {
    return jctx.memMode ? false : file.exists(`${jctx.rootPfx}${p}`);
}

function jlines(p) {
    if (p !== jctx.jlCur) {
        jctx.jlData = linesOf(jraw(p));
        jctx.jlCur = p;
    }
    return jctx.jlData;
}

function jline(p, off) {
    return lineAt(jlines(p).starts, off);
}

function jtext(p, ln) {
    const d = jlines(p);
    return ln >= 1 && ln <= d.n ? d.lines[ln - 1] : "";
}

function emitNote(id, p, ln, note, sev = "") {
    if (!jctx.isWanted(id)) return;
    jctx.emitResult(id, p, ln, normSnip(note), sev);
}

function emitAt(id, p, off, note) {
    const ln = jline(p, off);
    emitNote(id, p, ln, note || jtext(p, ln), "");
}

function jcode(p) {
    let c = jctx.codeCache.get(p);
    if (c === undefined) {
        c = mask(jraw(p), 1);
        jctx.codeCache.set(p, c);
    }
    return c;
}

const RE_CSRC = /^src\/.*\.[ch]$/;
function isCsrc(p) {
    return RE_CSRC.test(p);
}

function jfnsWithCode(p, code) {
    let list = jctx.fnByFile.get(p);
    if (list !== undefined) return list;
    const rawFns = splitFns(code);
    const keepHdr = RE_B02_MOD.test(p);
    list = new Array(rawFns.length);
    for (let i = 0; i < rawFns.length; i++) {
        const rf = rawFns[i];
        list[i] = {
            file: p,
            name: rf.name,
            open: rf.open,
            close: rf.close,
            params: rf.params,
            hdr: keepHdr ? rf.hdr : "",
        };
    }
    jctx.fnByFile.set(p, list);
    return list;
}

function jfns(p) {
    const list = jctx.fnByFile.get(p);
    if (list !== undefined) return list;
    return jfnsWithCode(p, jcode(p));
}

function fnLocalFirst(p, name) {
    const list = jctx.fnByFile.get(p);
    if (!list) return null;
    for (let i = 0; i < list.length; i++) {
        if (list[i].name === name) return list[i];
    }
    return null;
}

function fnLocalAll(p, name) {
    const list = jctx.fnByFile.get(p);
    if (!list) return null;
    let res = null;
    for (let i = 0; i < list.length; i++) {
        if (list[i].name === name) {
            if (!res) res = [list[i]];
            else res.push(list[i]);
        }
    }
    return res;
}

function fnIndex() {
    if (jctx.fnGlobal !== null) return jctx.fnGlobal;
    const idx = new Map();
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        if (!isCsrc(p)) continue;
        let list = jctx.fnByFile.get(p);
        if (list === undefined) {
            const c = jctx.codeCache.get(p) ?? mask(jraw(p), 1);
            list = jfnsWithCode(p, c);
        }
        for (let k = 0; k < list.length; k++) {
            const e = list[k];
            const prev = idx.get(e.name);
            if (prev === undefined) idx.set(e.name, e);
            else if (Array.isArray(prev)) prev.push(e);
            else idx.set(e.name, [prev, e]);
        }
    }
    jctx.fnGlobal = idx;
    return idx;
}

function fnDef(p, name) {
    const loc = fnLocalFirst(p, name);
    if (loc) return loc;
    const gl = fnIndex().get(name);
    if (!gl) return null;
    return Array.isArray(gl) ? gl[0] : gl;
}

function fnText(e, incl) {
    return jcode(e.file).slice(e.open, e.close + (incl ? 1 : 0));
}

function fnAtJ(p, idx) {
    const list = jfns(p);
    let best = null;
    for (let k = 0; k < list.length; k++) {
        if (list[k].open <= idx) best = list[k];
        else break;
    }
    return best && idx <= best.close ? best : null;
}

function firstWordHit(s, re, needEnd) {
    re.lastIndex = 0;
    let m;
    while ((m = re.exec(s)) !== null) {
        if (!wb(s, m.index)) continue;
        if (needEnd && /[A-Za-z0-9_]$/.test(m[0]) && iw(ch(s, m.index + m[0].length))) continue;
        return { pos: m.index, match: m[0] };
    }
    return null;
}

// ---- B01 ----
const RE_B01_HAS = /dyn_(pool_submit|aio_offload)/;
const RE_B01_CALL = /(dyn_pool_submit(_cpu)?|dyn_aio_offload(_cpu)?)\s*\(\s*(?:[^,()]|\([^()]*\))+,\s*([A-Za-z_][A-Za-z0-9_]*)\s*,/g;
const RE_B01_TOUCH = /JS_[A-Z][A-Za-z0-9_]*\s*\(|JSContext|ctx\s*->|JSValue/g;
const RE_B01_FN = /([A-Za-z_][A-Za-z0-9_]*)\s*\(/g;

function firstTouch(s) {
    return firstWordHit(s, RE_B01_TOUCH, true);
}

const RE_B01_KW = /^(if|for|while|switch|return|sizeof|typeof)$/;

function deepTouch(p, body, depth, seen) {
    if (depth >= 3) return null;
    const sc = scan(body, RE_B01_FN);
    for (let j = 0; j < sc.n; j++) {
        const nm = sc.match[j].replace(/\s*\($/, "");
        if (seen.has(nm) || RE_B01_KW.test(nm) || !wb(body, sc.pos[j])) continue;
        const d = fnDef(p, nm);
        if (!d) continue;
        seen.add(nm);
        const tb = fnText(d, false);
        const t = firstTouch(tb);
        if (t) return { name: nm, match: t.match };
        const sub = deepTouch(d.file, tb, depth + 1, seen);
        if (sub) return sub;
    }
    return null;
}

function j_B01() {
    const seen = new Set();
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        if (!isCsrc(p)) continue;
        const raw = jraw(p);
        if (raw.indexOf("dyn_pool_submit") === -1 && raw.indexOf("dyn_aio_offload") === -1) continue;
        jfns(p);
        const code = jcode(p);
        RE_B01_CALL.lastIndex = 0;
        let m;
        while ((m = RE_B01_CALL.exec(code)) !== null) {
            if (!wb(code, m.index)) continue;
            const name = m[4];
            let es = fnLocalAll(p, name);
            if (!es) {
                const gl = fnIndex().get(name);
                es = !gl ? [] : (Array.isArray(gl) ? gl : [gl]);
            }
            for (let ei = 0; ei < es.length; ei++) {
                const ent = es[ei];
                const key = `${ent.file}:${name}`;
                if (seen.has(key)) continue;
                seen.add(key);
                const body = fnText(ent, false);
                const t = firstTouch(body);
                if (t) {
                    emitAt("B01", ent.file, ent.open + t.pos, `work fn ${name} (submitted at ${p}:${jline(p, m.index)}) touches ${trim(t.match)}`);
                } else {
                    const dtSeen = new Set([name]);
                    const dt = deepTouch(ent.file, body, 0, dtSeen);
                    if (dt) {
                        emitAt("B01", ent.file, ent.open, `work fn ${name} (submitted at ${p}:${jline(p, m.index)}) calls ${dt.name} which touches ${trim(dt.match)}`);
                    }
                }
            }
        }
    }
}

// ---- B02 ----
const RE_B02_MOD = /^src\/modules\/.*\.c$/;
const RE_B02_CFUNC = /\(\s*JSContext\s*\*\s*[A-Za-z0-9_]+\s*,\s*JSValueConst\s+[A-Za-z0-9_]+\s*,\s*int\s+[A-Za-z0-9_]+\s*,\s*JSValueConst\s*\*\s*[A-Za-z0-9_]+/;
const RE_B02_CALL = /([A-Za-z0-9_]+)\s*\(/g;
const RE_B02_CODEC = /^(inflate[A-Za-z0-9_]*|deflate[A-Za-z0-9_]*|EVP_(Digest|Cipher|Encrypt|Decrypt|PKEY_sign|PKEY_verify|DigestSign|DigestVerify)[A-Za-z0-9_]*|SHA(1|224|256|384|512)(_Update|_Final)?|HMAC(_Update)?|PKCS5_[A-Za-z0-9_]+|BZ2_[A-Za-z0-9_]+|ZSTD_(de)?compress[A-Za-z0-9_]*|LZ4_[A-Za-z0-9_]+|Brotli[A-Za-z0-9_]+|[A-Za-z0-9_]+_(decompress|compress|encrypt|decrypt|inflate|deflate))$/;

function j_B02() {
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        if (!RE_B02_MOD.test(p)) continue;
        const fns = jfns(p);
        for (let k = 0; k < fns.length; k++) {
            const e = fns[k];
            if (!RE_B02_CFUNC.test(e.hdr)) continue;
            const body = fnText(e, false);
            if (!MM_B02.test(body)) continue;
            RE_B02_CALL.lastIndex = 0;
            let m;
            while ((m = RE_B02_CALL.exec(body)) !== null) {
                if (RE_B02_CODEC.test(m[1])) {
                    emitAt("B02", p, e.open + m.index, `${e.name} calls ${m[1]} on the JS thread`);
                    break;
                }
            }
        }
    }
}

// ---- C01 / C02 / C03 ----
function idsInto(s, set) {
    const parts = s.split(/[^A-Za-z0-9_$]+/);
    for (let i = 0; i < parts.length; i++) {
        let t = parts[i];
        if (!t) continue;
        if (t.charCodeAt(0) >= 48 && t.charCodeAt(0) <= 57) t = t.replace(/^[0-9]+/, "");
        if (t) set.add(t);
    }
}

export function usedName(s, name) {
    const L = s.length;
    const n = name.length;
    let from = 0;
    while (true) {
        const p = s.indexOf(name, from);
        if (p === -1) return false;
        from = p + 1;
        if (p > 0 && isWordCode(s.charCodeAt(p - 1))) continue;
        const e = p + n;
        if (e < L && isWordCode(s.charCodeAt(e))) continue;
        let j = e;
        while (j < L && /\s/.test(s[j])) j++;
        const c = j < L ? s[j] : "";
        if (c === ":" || c === "(" || c === "=") return true;
        let b = p - 1;
        while (b >= 0 && /\s/.test(s[b])) b--;
        if (b < p - 1 && b >= 7 && s.slice(b - 7, b + 1) === "function" && (b === 7 || !isWordCode(s.charCodeAt(b - 8)))) {
            return true;
        }
    }
}

function parseParams(t, open) {
    const L = t.length;
    let d = 0;
    let start = open + 1;
    const parts = [];
    for (let i = open; i < L; i++) {
        const c = t[i];
        if (c === "(" || c === "[" || c === "{") d++;
        else if (c === "<" && t[i - 1] !== "=") d++;
        else if (c === ")" || c === "]" || c === "}") {
            if (--d === 0) { parts.push(t.slice(start, i)); break; }
        } else if (c === ">" && t[i - 1] !== "=") d--;
        else if (c === "," && d === 1) { parts.push(t.slice(start, i)); start = i + 1; }
    }
    let req = 0, total = 0, rest = false;
    for (let k = 0; k < parts.length; k++) {
        let p = trim(parts[k]);
        if (!p || /^this\s*:/.test(p)) continue;
        if (p.startsWith("...")) { rest = true; continue; }
        total++;
        let opt = /^[A-Za-z0-9_$]+\s*\?/.test(p);
        if (p.replace(/=>/g, "").indexOf("=") !== -1) opt = true;
        if (!opt) req++;
    }
    return { req, total, rest };
}

function declName(m) {
    m = m.replace(/\s*\($/, "").replace(/\s*\??\s*$/, "");
    if (m.endsWith(">")) m = m.replace(/<.*$/, "").replace(/\s*\??\s*$/, "");
    const nm = /[A-Za-z_$][A-Za-z0-9_$]*$/.exec(m);
    return nm ? nm[0] : "";
}

const RE_C01_EXPORT = /JS_(CFUNC_(?:MAGIC_)?DEF|CGETSET_(?:MAGIC_)?DEF|ITERATOR_NEXT_DEF|PROP_[A-Za-z0-9_]+_DEF|ALIAS_DEF)\s*\(\s*"([^"]+)"(?:\s*,\s*([0-9]+))?/g;
const RE_C01_DECL = /(^|\n)[ \t]*(export\s+)?(declare\s+)?(static\s+)?(async\s+)?(function\s+)?[A-Za-z_$][A-Za-z0-9_$]*\s*(?:<(?:[^<>]|<[^<>]*>)*>)?\s*\(/g;
const RE_C01_KW = /^(if|for|while|switch|return|new|constructor|typeof|keyof|function)$/;

function j_C01() {
    const types = new Set();
    const mods = new Map();
    const modOrder = [];
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        if (/^src\/types\/.*\.d\.ts$/.test(p)) idsInto(mask(jraw(p), 1), types);
        const mm = /^src\/modules\/([^/]+)\//.exec(p);
        if (!mm) continue;
        const m = mm[1];
        let info = mods.get(m);
        if (!info) {
            info = { dts: "", dtsAll: [], srcs: [] };
            mods.set(m, info);
            modOrder.push(m);
        }
        if (p === `src/modules/${m}/${m}.d.ts`) info.dts = p;
        if (p.endsWith(".d.ts")) info.dtsAll.push(p);
        else if (/\.(c|h|js)$/.test(p)) info.srcs.push(p);
    }
    const pendingC02 = [];
    for (let a = 0; a < modOrder.length; a++) {
        const mod = modOrder[a];
        const info = mods.get(mod);
        if (!info.dts) continue;
        const t = mask(jraw(info.dts), 1);
        const tok = new Set();
        for (let j = 0; j < info.dtsAll.length; j++) {
            const dp = info.dtsAll[j];
            idsInto(dp === info.dts ? t : mask(jraw(dp), 1), tok);
        }
        const srctext = info.srcs.map(jraw).join("\n");
        const lens = new Map();
        const lOrder = [];
        for (let j = 0; j < info.srcs.length; j++) {
            const p = info.srcs[j];
            if (!p.endsWith(".c")) continue;
            const raw = jraw(p);
            if (raw.indexOf("JS_") === -1) continue;
            RE_C01_EXPORT.lastIndex = 0;
            let em;
            while ((em = RE_C01_EXPORT.exec(raw)) !== null) {
                if (!wb(raw, em.index)) continue;
                const name = em[2];
                const numStr = em[3] || "";
                if (/^\[|^Symbol\.|^(next|return|throw)$/.test(name)) continue;
                if (!tok.has(name) && !types.has(name)) {
                    emitAt("C01", p, em.index, `${mod}: "${name}" exported, not in any ${mod} d.ts (outside comments)`);
                }
                if (numStr !== "" && em[1].indexOf("CFUNC") !== -1) {
                    let arr = lens.get(name);
                    if (!arr) { arr = []; lens.set(name, arr); lOrder.push(name); }
                    arr.push({ file: p, off: em.index, num: parseInt(numStr, 10) });
                }
            }
        }
        const sigs = new Map();
        const sigList = [];
        const sc = scan(t, RE_C01_DECL);
        for (let k = 0; k < sc.n; k++) {
            let off = sc.pos[k];
            let m = sc.match[k];
            if (m[0] === "\n") { off++; m = m.slice(1); }
            const name = declName(m);
            if (RE_C01_KW.test(name)) continue;
            const pp = parseParams(t, off + m.length - 1);
            let s = sigs.get(name);
            if (!s) {
                s = { idx: off, req: pp.req, tot: pp.total, rest: false, isFn: false };
                sigs.set(name, s);
                sigList.push(name);
            }
            if (pp.req < s.req) s.req = pp.req;
            if (pp.total > s.tot) s.tot = pp.total;
            if (pp.rest) s.rest = true;
            if (/(^|[^A-Za-z0-9_])function\s/.test(m)) s.isFn = true;
        }
        for (let k = 0; k < sigList.length; k++) {
            const name = sigList[k];
            const s = sigs.get(name);
            if (!s.isFn) continue;
            if (srctext.indexOf(`"${name}"`) !== -1 || (name.indexOf("$") === -1 && usedName(srctext, name))) continue;
            if (name.indexOf("$") !== -1) {
                const en = ereEsc(name);
                if (new RegExp(`(^|[^A-Za-z0-9_])(function\\s+${en}($|[^A-Za-z0-9_])|${en}\\s*[:(=])`).test(srctext)) continue;
            }
            pendingC02.push({ mod, dts: info.dts, idx: s.idx, name, quoted: `"${name}"` });
        }
        for (let k = 0; k < lOrder.length; k++) {
            const name = lOrder[k];
            const s = sigs.get(name);
            if (!s) continue;
            const arr = lens.get(name);
            for (let u = 0; u < arr.length; u++) {
                const num = arr[u].num;
                if (num < s.req || (num > s.tot && !s.rest)) {
                    emitAt("C03", arr[u].file, arr[u].off, `${mod}: ${name} length ${num}, d.ts params ${s.req}..${s.tot}${s.rest ? "+rest" : ""}`);
                }
            }
        }
    }
    if (pendingC02.length > 0) {
        const uniqQuoted = Array.from(new Set(pendingC02.map((x) => x.quoted)));
        const mm = new MultiMatcher(uniqQuoted);
        const found = new Set();
        for (let i = 0; i < jctx.files.length && found.size < uniqQuoted.length; i++) {
            const p = jctx.files[i];
            if (!isCsrc(p)) continue;
            const raw = jraw(p);
            if (!mm.test(raw)) continue;
            const hits = mm.allIn(raw);
            for (let h = 0; h < hits.length; h++) found.add(uniqQuoted[hits[h].index]);
        }
        for (let i = 0; i < pendingC02.length; i++) {
            const x = pendingC02[i];
            if (!found.has(x.quoted)) emitAt("C02", x.dts, x.idx, `${x.mod}: ${x.name}() declared, no source names it`);
        }
    }
}

// ---- D01 / rule18 ----
export function kitIn(list, f) {
    let hit = false;
    for (let i = 0; i < list.length; i++) {
        const e = list[i];
        const neg = e.startsWith("!");
        const p = neg ? e.slice(1) : e;
        let m;
        if (p.endsWith("/")) m = f.startsWith(p);
        else if (/[*{]/.test(p)) {
            let rx = jctx.kitRxCache.get(p);
            if (!rx) {
                let s = p.replace(/[.+?^$()|[\]\\]/g, "\\$&").replace(/\*/g, "[^/]*");
                s = s.replace(/\{([^}]*)\}/g, (_, inner) => `(${inner.split(",").join("|")})`);
                rx = new RegExp(`^${s}$`);
                jctx.kitRxCache.set(p, rx);
            }
            m = rx.test(f);
        } else {
            m = f === p;
        }
        if (m) { if (neg) return false; hit = true; }
    }
    return hit;
}

const RE_R18_1_PROXY = /new Proxy($|[^A-Za-z0-9_])/;
const RE_R18_1_VALOF = /(^|[^A-Za-z0-9_])valueOf\s*[(:]/;
const RE_R18_1_TOSTR = /(^|[^A-Za-z0-9_])toString\s*[(:]/;
const RE_R18_1_GET = /(^|[^A-Za-z0-9_])get\s+[A-Za-z0-9_]+\s*\(\)\s*\{[^}]*throw/;
const RE_R18_2_NUL = /\\0($|[^0-9])|\\x00|\\u0000|\\u\{0\}|fromCharCode\(\s*0\s*\)/;
const RE_R18_3_LIM = /max_safe_integer|0x7fffffff|0xffffffff|2147483647|4294967295|number\.max_value|size_max|int_max/i;
const RE_R18_3_POW = /2\s*\*\*\s*(31|32|53)/;
const RE_R18_4_FAIL = /fail_at($|[^a-z0-9_])|_fail_at|malloc_fail|alloc_fail|fail_after|fault_inject|failing_malloc/i;
const RE_R18_5_GC = /(^|[^A-Za-z0-9_])(gc\s*\(\s*\)|WeakRef($|[^A-Za-z0-9_]))/;
const RE_R18_6_INT = /interrupt/i;

export function r18Col(k, p, s) {
    if (k === 1) {
        return (s.indexOf("Proxy") !== -1 && RE_R18_1_PROXY.test(s)) ||
            (s.indexOf("valueOf") !== -1 && RE_R18_1_VALOF.test(s)) ||
            (s.indexOf("toString") !== -1 && RE_R18_1_TOSTR.test(s)) ||
            s.indexOf("[Symbol.toPrimitive]") !== -1 ||
            (s.indexOf("throw") !== -1 && RE_R18_1_GET.test(s));
    }
    if (k === 2) {
        return (s.indexOf("\\") !== -1 || s.indexOf("fromCharCode") !== -1) &&
            RE_R18_2_NUL.test(s);
    }
    if (k === 4) {
        if (!p.endsWith(".c")) return false;
        return RE_R18_4_FAIL.test(s);
    }
    if (k === 5) {
        return s.indexOf("FinalizationRegistry") !== -1 || s.indexOf("JS_RunGC") !== -1 ||
            ((s.indexOf("gc") !== -1 || s.indexOf("WeakRef") !== -1) && RE_R18_5_GC.test(s));
    }
    if (k === 3) {
        return RE_R18_3_LIM.test(s) || (s.indexOf("**") !== -1 && RE_R18_3_POW.test(s));
    }
    return RE_R18_6_INT.test(s);
}

export function r18Mask(p, s) {
    let bits = 0;
    for (let k = 0; k < 6; k++) {
        if (r18Col(k + 1, p, s)) bits |= 1 << k;
    }
    return bits;
}

const R18_COLS = ["hostile", "nul", "limits", "mallocfail", "gc", "interrupt", "fuzz"];

function j_D01() {
    if (!jhas("tools/modules.tsv")) return;
    const fuzz = [];
    const byDir = new Map();
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        if (/^src\/fuzz\/.*\.c$/.test(p)) fuzz.push(p);
        const dm = /^tests\/[^/]+\//.exec(p);
        if (dm && /\.(js|mjs|c)$/.test(p)) {
            let arr = byDir.get(dm[0]);
            if (!arr) { arr = []; byDir.set(dm[0], arr); }
            arr.push(p);
        }
    }
    const chPaths = jctx.paths.filter((p) => /\.[ch]$/.test(p));
    // Pre-index fuzz files once so the 80-module loop does not rescan 110 files with big regexes.
    const fuzzMods = new Set();
    const fuzzTokSet = new Set();
    const reFuzzTok = /(?:^|\/)fuzz_[^\s"'<>(),;]+/g;
    const reFuzzMod = /modules\/([^/\s"'<>(),;]+)\//g;
    const indexFuzzText = (txt) => {
        reFuzzTok.lastIndex = 0;
        let m;
        while ((m = reFuzzTok.exec(txt)) !== null) fuzzTokSet.add(m[0]);
        reFuzzMod.lastIndex = 0;
        while ((m = reFuzzMod.exec(txt)) !== null) fuzzMods.add(m[1]);
    };
    for (let j = 0; j < fuzz.length; j++) {
        indexFuzzText(fuzz[j]);
        const fr = jraw(fuzz[j]);
        if (fr.indexOf("fuzz_") !== -1 || fr.indexOf("modules/") !== -1) indexFuzzText(fr);
    }
    const fuzzToks = Array.from(fuzzTokSet);
    const lines = jraw("tools/modules.tsv").split("\n");
    let tsv = "module\ttestFiles\thostile\tnul\tlimits\tmallocfail\tgc\tinterrupt\tfuzz\tgaps\n";
    const rows = [];
    for (let i = 1; i < lines.length; i++) {
        const c = lines[i].split("\t");
        if (c.length < 8 || c[1] !== "module") continue;
        const mod = c[0];
        let dirs = trim(c[7]).split(/\s+/).filter(Boolean);
        if (!dirs.length) dirs = [`tests/${mod}`];
        const tf = [];
        const seen = new Set();
        for (let d = 0; d < dirs.length; d++) {
            const dir = dirs[d].replace(/\/?$/, "/");
            if (/^tests\/[^/]+\/$/.test(dir)) {
                const arr = byDir.get(dir) || [];
                for (let j = 0; j < arr.length; j++) if (!seen.has(arr[j])) { seen.add(arr[j]); tf.push(arr[j]); }
            } else {
                for (let j = 0; j < jctx.files.length; j++) {
                    const jf = jctx.files[j];
                    if (jf.startsWith(dir) && /\.(js|mjs|c)$/.test(jf) && !seen.has(jf)) { seen.add(jf); tf.push(jf); }
                }
            }
        }
        const has = [0, 0, 0, 0, 0, 0, 0];
        let needMask = 63; // bits 0..5
        const pre = jctx.r18Pre;
        for (let j = 0; j < tf.length && needMask !== 0; j++) {
            const f = tf[j];
            if (pre && pre.has(f)) {
                const bits = pre.get(f);
                const got = bits & needMask;
                if (got) {
                    for (let k = 0; k < 6; k++) {
                        if (got & (1 << k)) has[k] = 1;
                    }
                    needMask &= ~got;
                }
                continue;
            }
            const v = jraw(f);
            for (let k = 0; k < 6; k++) {
                if ((needMask & (1 << k)) && r18Col(k + 1, f, v)) {
                    has[k] = 1;
                    needMask &= ~(1 << k);
                }
            }
        }
        const kl = trim(c[4]).split(/\s+/).filter(Boolean);
        const kits = [];
        const kseen = new Set();
        let hasWild = false;
        for (let j = 0; j < kl.length; j++) {
            if (!/[*{!]/.test(kl[j]) && !kl[j].endsWith("/")) {
                if (!kseen.has(kl[j])) { kseen.add(kl[j]); kits.push(kl[j]); }
            } else {
                hasWild = true;
            }
        }
        if (hasWild) {
            for (let j = 0; j < chPaths.length; j++) {
                if (!kseen.has(chPaths[j]) && kitIn(kl, chPaths[j])) { kseen.add(chPaths[j]); kits.push(chPaths[j]); }
            }
        }
        let alt = ereEsc(mod.replace(/-/g, "_"));
        for (let j = 0; j < kl.length; j++) {
            if (kl[j].endsWith("/")) {
                const kit = kl[j].slice(0, -1).replace(/^.*\//, "").replace(/-/g, "_");
                if (kit) {
                    alt += "|" + ereEsc(kit);
                    if (kit.endsWith("k") && kit.length > 1) alt += "|" + ereEsc(kit.slice(0, -1));
                }
            }
        }
        for (let j = 0; j < kits.length; j++) {
            const kit = kits[j].replace(/^.*\//, "").replace(/\.[ch]$/, "").replace(/^dyn-/, "").replace(/-/g, "_");
            alt += "|" + ereEsc(kit);
        }
        if (fuzzMods.has(mod)) {
            has[6] = 1;
        } else if (fuzzToks.length) {
            const mrx = new RegExp(`(^|/)fuzz_(${alt})`);
            for (let j = 0; j < fuzzToks.length; j++) {
                if (mrx.test(fuzzToks[j])) { has[6] = 1; break; }
            }
        }
        const gapList = [];
        for (let k = 0; k < 7; k++) if (!has[k]) gapList.push(R18_COLS[k]);
        const gaps = gapList.join(",");
        const row = `${mod}\t${tf.length}\t${has.join("\t")}\t${gaps}`;
        tsv += row + "\n";
        rows.push(row);
        if (gapList.length) {
            emitNote("D01", dirs[0].replace(/\/$/, ""), 1, `${mod} missing: ${gaps}`, gapList.length >= 4 ? "med" : "low");
        }
    }
    jctx.haveR18 = true;
    jctx.r18Rows = rows;
    jctx.r18Tsv = rows.length ? tsv : tsv + "\n";
}

// ---- E01 / E02 ----
function wordsOf(raw, key, set, ord) {
    const m = new RegExp(`(^|\\n)${key}="([^"]*)"`).exec(raw);
    if (!m) return;
    const parts = trim(m[2]).split(/\s+/).filter(Boolean);
    for (let i = 0; i < parts.length; i++) {
        if (!set.has(parts[i])) { set.add(parts[i]); ord.push(parts[i]); }
    }
}

const RE_E01_CASE = /(^|\n)[ \t]*[A-Za-z0-9_-]+(\s*\|\s*[A-Za-z0-9_-]+)*\)[ \t]*/g;
const RE_E01_C = /[A-Za-z0-9_./$-]+\.c/g;
const RE_E01_TNAME = /test_[A-Za-z0-9_]+/g;
const RE_E01_TESTS_C = /(^|\s)tests\/[A-Za-z0-9_./-]+\.c/g;
const RE_E01_MAIN = /int\s+main\s*\(/g;

function j_E01() {
    const run = "tests/ctest/run.sh";
    if (!jhas(run)) return;
    const raw = jraw(run);
    const targets = new Set();
    const to = [];
    wordsOf(raw, "TARGETS", targets, to);
    wordsOf(raw, "SAN_TARGETS", targets, to);
    const labs = [];
    const sc = scan(raw, RE_E01_CASE);
    for (let i = 0; i < sc.n; i++) {
        let off = sc.pos[i];
        let m = sc.match[i];
        const e = off + m.length;
        if (e < raw.length && raw[e] !== "\n") continue;
        if (m[0] === "\n") { off++; m = m.slice(1); }
        labs.push({ idx: off, bodyStart: e, label: m.replace(/^[ \t]*/, "").replace(/\)[ \t]*$/, "") });
    }
    const rIdx = new Map();
    const rBody = new Map();
    const ro = [];
    for (let i = 0; i < labs.length; i++) {
        const body = raw.slice(labs[i].bodyStart, i + 1 < labs.length ? labs[i + 1].idx : raw.length);
        const names = labs[i].label.split(/\s*\|\s*/);
        for (let k = 0; k < names.length; k++) {
            if (!rIdx.has(names[k])) ro.push(names[k]);
            rIdx.set(names[k], labs[i].idx);
            rBody.set(names[k], body);
        }
    }
    const inAny = new Set();
    const inT = new Set();
    for (let i = 0; i < ro.length; i++) {
        const name = ro[i];
        const body = rBody.get(name);
        let s = scan(body, RE_E01_C);
        for (let k = 0; k < s.n; k++) {
            if (iw(ch(body, s.pos[k] + s.match[k].length))) continue;
            const b = s.match[k].replace(/^.*\//, "");
            inAny.add(b);
            if (targets.has(name)) inT.add(b);
        }
        s = scan(body, RE_E01_TNAME);
        for (let k = 0; k < s.n; k++) {
            if (!wb(body, s.pos[k])) continue;
            const b = s.match[k] + ".c";
            inAny.add(b);
            if (targets.has(name)) inT.add(b);
        }
    }
    for (let i = 0; i < to.length; i++) {
        const t = to[i];
        if (!rIdx.has(t) && !t.startsWith("tsan-")) {
            emitAt("E02", run, Math.max(0, raw.indexOf(t)), `TARGETS entry ${t} has no case recipe`);
        }
    }
    for (let i = 0; i < ro.length; i++) {
        const name = ro[i];
        const body = rBody.get(name);
        const s = scan(body, RE_E01_TESTS_C);
        for (let k = 0; k < s.n; k++) {
            if (iw(ch(body, s.pos[k] + s.match[k].length))) continue;
            const q = trim(s.match[k]);
            if (!jhas(q)) emitAt("E02", run, rIdx.get(name), `recipe ${name} names missing ${q}`);
        }
    }
    let oth = null;
    for (let i = 0; i < jctx.files.length; i++) {
        const f = jctx.files[i];
        if (!/^tests\/(.*\/)?test_[^/]*\.c$/.test(f)) continue;
        const body = jraw(f);
        const hit = firstWordHit(body, RE_E01_MAIN, false);
        if (!hit) continue;
        const b = f.replace(/^.*\//, "");
        const t = b.replace(/\.c$/, "").replace(/_/g, "-");
        if (inT.has(b) || targets.has(t)) continue;
        if (inAny.has(b)) emitAt("E01", f, hit.pos, `${b} has a run.sh recipe that is not in TARGETS`);
        else {
            if (oth === null) {
                oth = [];
                for (let j = 0; j < jctx.files.length; j++) {
                    const of = jctx.files[j];
                    if (of !== run && (/\.(sh|bash)$/.test(of) || /^tools\/.*\.js$/.test(of))) oth.push(jraw(of));
                }
            }
            let found = false;
            for (let k2 = 0; k2 < oth.length && !found; k2++) if (oth[k2].indexOf(b) !== -1) found = true;
            if (!found) emitAt("E01", f, hit.pos, `${b} is built by no run.sh recipe or other script`);
        }
    }
}

// ---- E03 / E06 / E08 / E09 ----
const RE_E03_FAST = / assert\(| throw | eq\(| ok\(| check\(|\.eq\(|\.ok\(/;
const RE_E03_ASSERT = /(^|[^A-Za-z0-9_])(assert[A-Za-z0-9_]*\s*\(|throw($|[^A-Za-z0-9_])|exit\s*\(|fail[A-Za-z0-9_]*\s*\(|expect[A-Za-z0-9_]*\s*\(|check[A-Za-z0-9_]*\s*\(|eq\s*\(|ok\s*\(|deepEqual|same\s*\(|t\.[A-Za-z0-9_]+\s*\(|run[A-Za-z0-9_]*\s*\(|case[A-Za-z0-9_]*\s*\(|test[A-Za-z0-9_]*\s*\()|from\s+["'][^"']*\/lib\/(kit|assert|harness|check)/;
const RE_E09_SEC = /(^|\n)const\s+([A-Za-z0-9_]+)\s*=\s*[A-Za-z0-9_]*[sS]ections\s*\(/;
const RE_E06_ENSURE = /ensure(Redis|Postgres|Exim|Mailpit)\s*\(/g;
const RE_E06_STOP = /(^|[^A-Za-z0-9_])(stop|teardown)[A-Za-z0-9_]*\s*\(/;
const RE_E08_REF = /(test|bb)_[A-Za-z0-9_-]+\.js["'`]/g;
const RE_E08_EXEC = /(^|[^A-Za-z0-9_])(import|from)($|[^A-Za-z0-9_])|Worker|Exec|Spawn|spawn|exec|run[A-Za-z0-9_]*\(|DYNAJS|dynajs|argv|\[\s*["'][^"']*["']\s*,/;
const RE_E08_SKIP = /test262|tests\.txt|suites|known-unrun|skip|allow/;

function lineOfText(s, off) {
    let ln = 1;
    let start = 0;
    for (let i = 0; i < off; i++) {
        if (s.charCodeAt(i) === 10) { ln++; start = i + 1; }
    }
    const end = s.indexOf("\n", off);
    return { ln, line: end === -1 ? s.slice(start) : s.slice(start, end) };
}

const MM_E03_NONSUITE = new MultiMatcher(["ensure", "test_", "bb_"]);
const RE_E03_SUITE_PATH = /^tests\/.*\/(test_|bb_)[^/]*\.js$/;
const RE_E03_EXCL_DIR = /^tests\/(sdl|ui|raylib|uring|agent)\//;

function isSuitePath(p) {
    return RE_E03_SUITE_PATH.test(p) && !p.includes("/lib/") && !p.endsWith("_child.js") && !RE_E03_EXCL_DIR.test(p);
}

// Per-file scan for E03/E06/E09/E08 runnable inside line shards while `raw` is already in RAM.
export function e03ScanFile(f, raw) {
    const isSuite = isSuitePath(f);
    if (!isSuite && !MM_E03_NONSUITE.test(raw)) return null;
    let hits = null;
    const push = (row) => { if (!hits) hits = []; hits.push(row); };
    const fbase = f.replace(/^.*\//, "");
    if (isSuite) {
        if (!RE_E03_FAST.test(raw) && !RE_E03_ASSERT.test(raw)) {
            push(["E3", 1, `${fbase} has no assertion`]);
        }
        if (raw.indexOf("ections") !== -1 && /lib\/kit\.js["']/.test(raw)) {
            const sm = RE_E09_SEC.exec(raw);
            if (sm) {
                const off = sm[0][0] === "\n" ? sm.index + 1 : sm.index;
                const v = sm[2];
                if (!new RegExp(`(^|[^A-Za-z0-9_])${ereEsc(v)}\\.end\\s*\\(`).test(raw)) {
                    const ln = lineOfText(raw, off).ln;
                    push(["E9", ln, `${v} = sections(...) never calls ${v}.end()`]);
                }
            }
        }
    }
    if (f !== "tests/lib/services.js" && raw.indexOf("ensure") !== -1) {
        const st = firstWordHit(raw, RE_E06_ENSURE, false);
        if (st && !RE_E06_STOP.test(raw)) {
            const ln = lineOfText(raw, st.pos).ln;
            push(["E6", ln, `${trim(st.match)} without stopStarted()/stop`]);
        }
    }
    if (raw.indexOf("test_") !== -1 || raw.indexOf("bb_") !== -1) {
        const sc = scan(raw, RE_E08_REF);
        let last = -1;
        for (let k = 0; k < sc.n; k++) {
            const at = sc.pos[k] - 1;
            if (at < 0 || at < last || !inSet(raw[at], "\"'`/")) continue;
            last = sc.pos[k] + sc.match[k].length;
            const ref = sc.match[k].slice(0, -1);
            const lot = lineOfText(raw, at);
            if (!RE_E08_EXEC.test(lot.line) || RE_E08_SKIP.test(lot.line.toLowerCase())) continue;
            push(["E8", lot.ln, ref]);
        }
    }
    return hits;
}

function j_E03() {
    const skip = new Set();
    if (jhas("tests/known-unrun.txt")) {
        const lines = jraw("tests/known-unrun.txt").split("\n");
        for (let i = 0; i < lines.length; i++) {
            if (lines[i] && !lines[i].startsWith("#")) skip.add(trim(lines[i].split("\t")[0]));
        }
    }
    const suite = new Set();
    const names = new Map();
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        if (isSuitePath(p) && !skip.has(p)) {
            suite.add(p);
            names.set(p.replace(/^.*\//, ""), p);
        }
    }
    const hit = new Set();
    if (jctx.e03Pre !== null) {
        for (let i = 0; i < jctx.files.length; i++) {
            const rows = jctx.e03Pre.get(i);
            if (!rows) continue;
            const f = jctx.files[i];
            const fbase = f.replace(/^.*\//, "");
            for (let k = 0; k < rows.length; k++) {
                const [kind, ln, msg] = rows[k];
                if (kind === "E3") {
                    if (suite.has(f)) emitNote("E03", f, ln, msg, "");
                } else if (kind === "E9") {
                    if (suite.has(f)) emitNote("E09", f, ln, msg, "");
                } else if (kind === "E6") {
                    emitNote("E06", f, ln, msg, "");
                } else if (kind === "E8") {
                    const t = names.get(msg);
                    if (!t || t === f || hit.has(t) || jraw(t).indexOf(fbase) !== -1) continue;
                    hit.add(t);
                    emitNote("E08", t, 1, `${msg} referenced by ${f}:${ln}`, "");
                }
            }
        }
        return;
    }
    for (let i = 0; i < jctx.files.length; i++) {
        const f = jctx.files[i];
        if (!/^tests\/.*\.(js|mjs)$/.test(f)) continue;
        const raw = jraw(f);
        const isSuite = suite.has(f);
        if (!isSuite && !MM_E03_NONSUITE.test(raw)) continue;
        const fbase = f.replace(/^.*\//, "");
        if (isSuite) {
            if (!RE_E03_FAST.test(raw) && !RE_E03_ASSERT.test(raw)) emitNote("E03", f, 1, `${fbase} has no assertion`, "");
            if (raw.indexOf("ections") !== -1 && /lib\/kit\.js["']/.test(raw)) {
                const sm = RE_E09_SEC.exec(raw);
                if (sm) {
                    const off = sm[0][0] === "\n" ? sm.index + 1 : sm.index;
                    const v = sm[2];
                    if (!new RegExp(`(^|[^A-Za-z0-9_])${ereEsc(v)}\\.end\\s*\\(`).test(raw)) {
                        emitAt("E09", f, off, `${v} = sections(...) never calls ${v}.end()`);
                    }
                }
            }
        }
        if (f !== "tests/lib/services.js" && raw.indexOf("ensure") !== -1) {
            const st = firstWordHit(raw, RE_E06_ENSURE, false);
            if (st && !RE_E06_STOP.test(raw)) {
                emitAt("E06", f, st.pos, `${trim(st.match)} without stopStarted()/stop`);
            }
        }
        if (raw.indexOf("test_") === -1 && raw.indexOf("bb_") === -1) continue;
        const sc = scan(raw, RE_E08_REF);
        let last = -1;
        for (let k = 0; k < sc.n; k++) {
            const at = sc.pos[k] - 1;
            if (at < 0 || at < last || !inSet(raw[at], "\"'`/")) continue;
            last = sc.pos[k] + sc.match[k].length;
            const ref = sc.match[k].slice(0, -1);
            const t = names.get(ref);
            if (!t || t === f || hit.has(t) || jraw(t).indexOf(fbase) !== -1) continue;
            const lot = lineOfText(raw, at);
            if (!RE_E08_EXEC.test(lot.line) || RE_E08_SKIP.test(lot.line.toLowerCase())) continue;
            hit.add(t);
            emitNote("E08", t, 1, `${ref} referenced by ${f}:${lot.ln}`, "");
        }
    }
}

// ---- E07 ----
function j_E07() {
    const ku = "tests/known-unrun.txt";
    if (!jhas(ku)) return;
    const lines = jraw(ku).split("\n");
    for (let i = 0; i < lines.length; i++) {
        const p = trim(lines[i].split("\t")[0]);
        if (!p || p.startsWith("#") || !p.endsWith(".js")) continue;
        if (!jhas(p) && !jexists(p)) emitNote("E07", ku, i + 1, `${p} (known-unrun) does not exist`, "");
    }
}

// ---- F07b ----
function j_F07b() {
    for (let i = 0; i < jctx.paths.length; i++) {
        const p = jctx.paths[i];
        if (/\.py[co]?$/.test(p) || /(^|\/)__pycache__(\/|$)/.test(p)) emitNote("F07b", p, 1, p, "");
    }
}

// ---- H01 ----
const RE_H01_LOG = /\.log($|[^A-Za-z0-9_])|ledger\.tsv|summary\.txt/;
const RE_H01_VAR = /^\s*(local\s+|export\s+)?([A-Za-z_][A-Za-z0-9_]*)=\$\(/;
const RE_H01_MAP = /(mapfile|readarray)\s+(?:-[A-Za-z0-9_]+\s+)*([A-Za-z_][A-Za-z0-9_]*)\s*<\s*<\(/;
const RE_H01_RUN = /(^|[^A-Za-z0-9_])(run2\.sh|merge[A-Za-z0-9_]*\.sh)($|[^A-Za-z0-9_])/;

function runFromLog(p, raw) {
    if (raw.indexOf(".log") === -1 && raw.indexOf("ledger.tsv") === -1 && raw.indexOf("summary.txt") === -1) return;
    const lines = raw.split("\n");
    const vars = [];
    const seen = new Set();
    for (let i = 0; i < lines.length; i++) {
        const l = lines[i];
        let m = RE_H01_VAR.exec(l);
        if (m && RE_H01_LOG.test(l.slice(m[0].length))) {
            if (!seen.has(m[2])) { seen.add(m[2]); vars.push(m[2]); }
        }
        m = RE_H01_MAP.exec(l);
        if (m && RE_H01_LOG.test(l.slice(m.index + m[0].length))) {
            if (!seen.has(m[2])) { seen.add(m[2]); vars.push(m[2]); }
        }
        if (RE_H01_RUN.test(l) && !/^\s*#/.test(l)) {
            const dm = /\$\([^)]*/.exec(l);
            const direct = dm ? dm[0] : "";
            let via = "";
            for (let k = 0; k < vars.length && !via; k++) {
                if (new RegExp(`\\$\\{?${ereEsc(vars[k])}($|[^A-Za-z0-9_])`).test(l)) via = vars[k];
            }
            if ((direct && RE_H01_LOG.test(direct)) || via) {
                const msg = via ? `run list $${via} comes from a log` : `run list from a log: ${u16head(trim(l), 120)}`;
                emitNote("H01", p, i + 1, msg, "");
            }
        }
    }
}

function j_H01() {
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        if (!/\.(sh|bash)$/.test(p)) continue;
        const raw = jraw(p);
        if (raw.indexOf("run2.sh") !== -1 || raw.indexOf("merge") !== -1) runFromLog(p, raw);
    }
    for (let i = 0; i < jctx.aux.length; i++) {
        const ax = jctx.aux[i];
        if (/\.(sh|bash)$/.test(ax.path) && (ax.text.indexOf("run2.sh") !== -1 || ax.text.indexOf("merge") !== -1)) {
            runFromLog(ax.path, ax.text);
        }
    }
}

// ---- H02 ----
function localDateStr(secs) {
    const d = new Date(secs * 1000);
    const y = d.getFullYear();
    const m = String(d.getMonth() + 1).padStart(2, "0");
    const day = String(d.getDate()).padStart(2, "0");
    return `${y}-${m}-${day}`;
}

function j_H02() {
    const map = jctx.memMode ? (jctx.mem.get(".obj/cov/map.tsv") || "") : jctx.covHead;
    const merges = jctx.memMode ? (jctx.mem.get(".agent-work/merges.tsv") || "") : jctx.covMerges;
    if (!map) return;
    const head = map.split("\n")[0];
    const bm = /\tbuilt=([0-9]+)/.exec(head);
    if (!bm) {
        emitNote("H02", ".obj/cov/map.tsv", 1, "map.tsv has no built= header: rebuild with tools/coverage-map.js all", "");
        return;
    }
    const day = localDateStr(parseInt(bm[1], 10));
    const mlines = merges.split("\n");
    let rows = 0, newer = 0;
    for (let i = 0; i < mlines.length; i++) {
        if (/^[0-9]{4}-[0-9]{2}-[0-9]{2}\t/.test(mlines[i])) {
            rows++;
            if (mlines[i].slice(0, 10) > day) newer++;
        }
    }
    const mm = /\tmerges=([0-9]+)/.exec(head);
    const count = mm ? rows - parseInt(mm[1], 10) : newer;
    if (count > 20) {
        emitNote("H02", ".obj/cov/map.tsv", 1, `built ${day}, ${count} merges since (limit 20): rebuild with tools/coverage-map.js all`, "");
    }
}

// ---- F09 ----
const RE_F09 = /brew\s+services\s+(start|run|restart)/g;
const RE_F09_STOP = /brew\s+services\s+stop($|[^A-Za-z0-9_])/;

function j_F09() {
    for (let i = 0; i < jctx.files.length; i++) {
        const f = jctx.files[i];
        if (!/\.(sh|bash)$/.test(f) && !/^tools\/.*\.js$/.test(f)) continue;
        const raw = jraw(f);
        if (raw.indexOf("brew") === -1) continue;
        RE_F09.lastIndex = 0;
        let m;
        while ((m = RE_F09.exec(raw)) !== null) {
            if (iw(ch(raw, m.index + m[0].length))) continue;
            if (!RE_F09_STOP.test(raw)) emitAt("F09", f, m.index, m[0]);
            break;
        }
    }
}

// ---- F26 ----
const ALLOWED_MD = new Set(["README.md", "CLAUDE.md", "AGENT.md", "tools/ISSUES.md"]);

function j_F26() {
    const list = jctx.haveGit ? jctx.gitFiles : jctx.paths;
    for (let i = 0; i < list.length; i++) {
        const p = list[i];
        if (!p.toLowerCase().endsWith(".md") || ALLOWED_MD.has(p) || p.startsWith(".agent-work/") || (jctx.agentTree && p.startsWith("tmp/"))) continue;
        emitNote("F26", p, 1, `${p} is markdown that git add -A would commit`, "");
    }
}

// ---- A24 ----
const MUST_BASE = new Set([
    "JS_ToInt32", "JS_ToInt64", "JS_ToUint32", "JS_ToFloat64", "JS_ToIndex",
    "JS_ToBigInt64", "JS_ToInt32Clamp", "JS_ToInt64Clamp", "JS_ToInt32Sat",
    "JS_ToInt64Sat", "wst_drop_exc", "dyn_exc_drop",
]);
const RE_MUST_DECL = /(^|\n)[ \t]*(?:[A-Za-z_][A-Za-z0-9_]*[ \t\n]+|[A-Za-z_][A-Za-z0-9_]*[ \t\n]*\*+[ \t\n]*)+([A-Za-z_][A-Za-z0-9_]*)[ \t]*\(/g;
const RE_MUST_BADPRE = /(^|[^A-Za-z0-9_])(return|else|case|goto|if|while|for|do|switch|sizeof|typedef|define|undef|include)($|[^A-Za-z0-9_])/;
const RE_MUST_QUAL = /^(static|inline|extern|const|volatile|register|__inline__|__attribute__|DYN_MUST_USE|DYN_[A-Za-z0-9_]*INLINE[A-Za-z0-9_]*)$/;

function mustNames() {
    const gl = new Map();
    const loc = new Map();
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        if (!isCsrc(p)) continue;
        const hdr = p.endsWith(".h");
        const dshdr = /^src\/core\/ds\/[^/]+\.h$/.test(p);
        if (!dshdr && !MM_MUST.test(jraw(p))) continue;
        const code = jcode(p);
        const segs = code.split(/[;{}]/);
        for (let g = 0; g < segs.length; g++) {
            const seg = segs[g];
            if (!dshdr && !MM_MUST.test(seg)) continue;
            if (dshdr && seg.indexOf("(") === -1) continue;
            const text = g > 0 ? ")" + seg : seg;
            RE_MUST_DECL.lastIndex = 0;
            let m;
            while ((m = RE_MUST_DECL.exec(text)) !== null) {
                const full = m[0].replace(/^\n?[ \t]*/, "").replace(/[ \t]*\($/, "");
                const name = m[2];
                const pre = full.slice(0, full.length - name.length);
                if (pre.indexOf("DYN_MUST_USE") === -1 && !MUST_BASE.has(name) && !(dshdr && /^dyn_ds_[A-Za-z0-9_]+$/.test(name))) continue;
                if (RE_MUST_BADPRE.test(pre) || /^[A-Z_][A-Z0-9_]*$/.test(name)) continue;
                const must = /(^|[^A-Za-z0-9_])DYN_MUST_USE($|[^A-Za-z0-9_])/.test(pre);
                const ds = dshdr && /^dyn_ds_[A-Za-z0-9_]+$/.test(name);
                if (!must && !MUST_BASE.has(name) && !ds) continue;
                let isstatic = false;
                const typeParts = [];
                const words = trim(pre.replace(/\*/g, " * ")).split(/\s+/).filter(Boolean);
                for (let j = 0; j < words.length; j++) {
                    if (words[j] === "static") isstatic = true;
                    if (RE_MUST_QUAL.test(words[j])) continue;
                    typeParts.push(words[j]);
                }
                const type = typeParts.join(" ");
                const isvoid = type === "void";
                if (ds && !must && type !== "int") continue;
                if (isstatic && !hdr) {
                    const key = `${p}\0${name}`;
                    loc.set(key, loc.get(key) === "void" || isvoid ? "void" : "val");
                } else {
                    gl.set(name, gl.get(name) === "void" || isvoid ? "void" : "val");
                }
            }
        }
    }
    return { gl, loc };
}

const RE_IF_OPEN = /if\s*\(/g;

function numGuarded(c, from, to, val) {
    if (c.slice(from, to).indexOf("JS_IsNumber") === -1) return false;
    const ve = ereEsc(val).replace(/\\\[/g, "\\s*\\[\\s*").replace(/\\\]/g, "\\s*\\]");
    const negRe = new RegExp(`!\\s*JS_IsNumber\\s*\\(\\s*${ve}\\s*\\)`);
    const posRe = new RegExp(`JS_IsNumber\\s*\\(\\s*${ve}\\s*\\)`, "g");
    const s = c.slice(0, to);
    const t = s.slice(from);
    const sc = scan(t, RE_IF_OPEN);
    for (let i = 0; i < sc.n; i++) {
        if (!wb(t, sc.pos[i])) continue;
        const o = from + sc.pos[i] + sc.match[i].length - 1;
        const e = closeParen(s, o);
        if (e === -1) continue;
        const cond = s.slice(o + 1, e);
        let posok = false;
        posRe.lastIndex = 0;
        let pm;
        while (!posok && (pm = posRe.exec(cond)) !== null) {
            if (wb(cond, pm.index) && !/!\s*$/.test(cond.slice(0, pm.index))) posok = true;
        }
        if (posok && cond.indexOf("||") === -1) {
            let t0 = e + 1;
            while (t0 < c.length && /\s/.test(c[t0])) t0++;
            if (c[t0] === "{") { if (braceEnd(c, t0) > to) return true; }
            else if (t0 === to) return true;
        }
        if (!negRe.test(cond)) continue;
        const tmp = cond.replace(new RegExp(`&&\\s*!\\s*JS_Is(Bool|Null|Undefined)\\s*\\(\\s*${ve}\\s*\\)`, "g"), "");
        if (tmp.indexOf("&&") !== -1) continue;
        const rest = s.slice(e + 1).replace(/^\s+/, "");
        if (rest.startsWith("{")) {
            const k = braceEnd(rest, 0);
            if (k !== -1 && /(^|[^A-Za-z0-9_])(return|goto)($|[^A-Za-z0-9_])/.test(rest.slice(1, k))) return true;
        } else if (/^(return|goto)($|[^A-Za-z0-9_])/.test(rest)) {
            return true;
        }
    }
    return false;
}

function stmtStartJ(p, c, idx) {
    let i = idx - 1;
    while (i >= 0 && /\s/.test(c[i])) i--;
    if (i < 0) return true;
    const ch_ = c[i];
    if (ch_ === ";" || ch_ === "{" || ch_ === "}" || ch_ === ":") return true;
    if (/(^|[^A-Za-z0-9_])else$/.test(c.slice(Math.max(0, i - 4), i + 1))) return true;
    if (ch_ !== ")") return false;
    const ln = jline(p, i);
    const ldata = jlines(p);
    const line = c.slice(ldata.starts[ln - 1], ldata.starts[ln - 1] + ldata.lines[ln - 1].length);
    return /^\s*(\}\s*)?(else\s+)?(if|while|for)($|[^A-Za-z0-9_])/.test(line);
}

function mustCheckCall(p, c, idx, name, cast) {
    if (!stmtStartJ(p, c, idx) || /^\s*#/.test(jtext(p, jline(p, idx)))) return false;
    let k = idx - 1;
    while (k >= 0 && /\s/.test(c[k])) k--;
    if (k >= 0 && c[k] === ":") {
        let j;
        for (j = k - 1; j >= 0; j--) if (c[j] === ";" || c[j] === "{" || c[j] === "}") break;
        if (c.slice(j + 1, k).indexOf("?") !== -1) return false;
    }
    const open = c.indexOf("(", idx + cast + name.length);
    if (open === -1) return false;
    const cl = closeParen(c, open);
    if (cl === -1 || !/^\s*;/.test(c.slice(cl + 1, cl + 40))) return false;
    const semi = c.indexOf(";", cl);
    const after = c.slice(semi + 1, semi + 120);
    if (name.indexOf("drop") !== -1 && /^\s*(return\s+(-\s*[0-9]+|JS_EXCEPTION|NULL)\s*;|goto\s+[A-Za-z0-9_]+\s*;)/.test(after)) return false;
    if (name.startsWith("JS_To")) {
        const args = c.slice(open + 1, cl).split(",");
        const val = (args.length ? args[args.length - 1] : "").replace(/\s+/g, "");
        const f = fnAtJ(p, idx);
        if (val && f && /^JS_To(Int32|Int64|Uint32|Float64)(Clamp|Sat)?$/.test(name) && numGuarded(c, f.open, idx, val)) return false;
        const dm = /^((func_)?data)\[/.exec(val);
        if (dm && f && new RegExp(`(^|[^A-Za-z0-9_])JSValue(Const)?\\s*\\*\\s*${ereEsc(dm[1])}\\s*(,|$)`).test(f.params)) return false;
    }
    return true;
}

function j_A24() {
    const { gl, loc } = mustNames();
    const nm = new Set();
    for (const [k, v] of gl) if (v === "val") nm.add(k);
    for (const [k, v] of loc) if (v === "val") nm.add(k.slice(k.indexOf("\0") + 1));
    if (nm.size === 0) return;
    const nmList = Array.from(nm);
    const mmNm = new MultiMatcher(nmList);
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        if (!isCsrc(p) || !mmNm.test(jraw(p))) continue;
        const code = jcode(p);
        const hits = mmNm.allIn(code);
        for (let h = 0; h < hits.length; h++) {
            const name = nmList[hits[h].index];
            const off = hits[h].at;
            const end = off + name.length;
            if (inSet(pc(code, off), WORD_STR + ".>")) continue;
            if (end < code.length && isWordCode(code.charCodeAt(end))) continue;
            let k = end;
            while (k < code.length) {
                const c = code.charCodeAt(k);
                if (c === 32 || c === 9 || c === 10 || c === 13 || c === 12 || c === 11) k++;
                else break;
            }
            if (k >= code.length || code.charCodeAt(k) !== 40) continue; // '('
            if (gl.get(name) !== "val" && loc.get(`${p}\0${name}`) !== "val") continue;
            const pre = code.slice(Math.max(0, off - 80), off);
            const cm = /\(\s*void\s*\)\s*$/.exec(pre);
            const cast = cm ? pre.length - cm.index : 0;
            const idx = off - cast;
            if (mustCheckCall(p, code, idx, name, cast)) {
                emitNote("A24", p, jline(p, off), `${name}() result ${cast ? "(void)-cast" : "dropped"}: ${trim(jtext(p, jline(p, idx)))}`, "");
            }
        }
    }
}

// ---- C09 ----
const RE_C09_MAT = /(^|[^A-Za-z0-9_])([A-Za-z0-9_]*_(iter|arr|array)[A-Za-z0-9_]*_take|JS_NewArray[A-Za-z0-9_]*|js_create_array|JS_NewArrayFrom[A-Za-z0-9_]*)\s*\(/;
const RE_C09_LOOP = /(^|[^A-Za-z0-9_])(for|while)\s*\(/;
const RE_C09_WRAP = /^\s*\{\s*(\(void\)\s*[A-Za-z0-9_]+;\s*)*return\s+[A-Za-z_][A-Za-z0-9_]*\s*\([^;]*\)\s*;\s*\}\s*$/;
const RE_C09_RET = /return\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(/g;
const RE_C09_DEF = /JS_CFUNC_(?:MAGIC_)?DEF\s*\(\s*"(keys|values|entries|\[Symbol\.iterator\])"\s*,\s*[0-9]+\s*,\s*([A-Za-z_][A-Za-z0-9_]*)/g;

function matWalk(p, name, depth) {
    if (/snapshot|toarray|to_array/.test(name.toLowerCase())) return name;
    const e = fnDef(p, name);
    if (!e) return "";
    const b = fnText(e, true);
    if (RE_C09_MAT.test(b) && RE_C09_LOOP.test(b) && !RE_C09_WRAP.test(b)) return name;
    if (depth > 0) {
        const sc = scan(b, RE_C09_RET);
        for (let i = 0; i < sc.n; i++) {
            if (!wb(b, sc.pos[i])) continue;
            const c = sc.match[i].replace(/^return\s+/, "").replace(/\s*\($/, "");
            const r = matWalk(p, c, depth - 1);
            if (r) return `${name} -> ${r}`;
        }
    }
    return "";
}

function j_C09() {
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        if (!RE_B02_MOD.test(p)) continue;
        const raw = jraw(p);
        if (raw.indexOf("JS_CFUNC_") === -1) continue;
        jfns(p);
        RE_C09_DEF.lastIndex = 0;
        let m;
        while ((m = RE_C09_DEF.exec(raw)) !== null) {
            if (!wb(raw, m.index)) continue;
            const r = matWalk(p, m[2], 1);
            if (r) emitAt("C09", p, m.index, `${m[1]} bound to ${r} (copies the collection)`);
        }
    }
}

// ---- C10 ----
function topSplit(s, sep) {
    const out = [];
    let d = 0;
    let start = 0;
    for (let i = 0; i < s.length; i++) {
        const c = s[i];
        if (c === "(" || c === "[" || c === "{" || (c === "<" && s[i - 1] !== "=")) d++;
        else if (c === ")" || c === "]" || c === "}" || (c === ">" && s[i - 1] !== "=")) d--;
        else if (c === sep && d === 0) { out.push(s.slice(start, i)); start = i + 1; }
    }
    out.push(s.slice(start));
    return out;
}

function dtsShape(type, alias, depth) {
    const parts = topSplit(type, "|");
    const res = new Set();
    for (let i = 0; i < parts.length; i++) {
        const t = trim(parts[i]).replace(/^readonly\s+/, "");
        const m = /^([A-Za-z_$][A-Za-z0-9_$]*)/.exec(t);
        if (!m) continue;
        const name = m[1];
        if (!/^\s*(<|$)/.test(t.slice(name.length))) continue;
        if (name === "Iterable" || name === "ArrayLike") res.add(name);
        else if (alias.has(name) && depth < 3) {
            for (const s of dtsShape(alias.get(name), alias, depth + 1)) res.add(s);
        }
    }
    return res;
}

const RE_ALIAS = /type\s+([A-Za-z_$][A-Za-z0-9_$]*)\s*(?:<[^=]*>)?\s*=\s*([^;]+);/g;
function aliasInto(t, alias) {
    RE_ALIAS.lastIndex = 0;
    let m;
    while ((m = RE_ALIAS.exec(t)) !== null) {
        if (!wb(t, m.index)) continue;
        alias.set(m[1], m[2]);
    }
}

function closeAny(s, i) {
    let d = 0;
    for (let k = i; k < s.length; k++) {
        const c = s[k];
        if (c === "(" || c === "[" || c === "{") d++;
        else if ((c === ")" || c === "]" || c === "}") && --d === 0) return k;
    }
    return -1;
}

const RE_DTS_CLS = /(class|interface)\s+([A-Za-z_$][A-Za-z0-9_$]*)[^{;]*\{/g;
const RE_DTS_FN = /(^|\n)[ \t]*(export\s+)?(declare\s+)?(static\s+)?(async\s+)?(function\s+)?[A-Za-z_$][A-Za-z0-9_$]*\s*\??\s*(?:<(?:[^<>]|<(?:[^<>]|<[^<>]*>)*>)*>)?\s*\(/g;

function dtsScan(t, alias) {
    const classes = [];
    RE_DTS_CLS.lastIndex = 0;
    let m;
    while ((m = RE_DTS_CLS.exec(t)) !== null) {
        if (!wb(t, m.index)) continue;
        const open = m.index + m[0].length - 1;
        classes.push({ name: m[2], open, close: braceEnd(t, open) });
    }
    const decls = [];
    const byName = new Map();
    const sc = scan(t, RE_DTS_FN);
    for (let i = 0; i < sc.n; i++) {
        let off = sc.pos[i];
        let ms = sc.match[i];
        if (ms[0] === "\n") { off++; ms = ms.slice(1); }
        const name = declName(ms);
        const open = off + ms.length - 1;
        const cl = closeAny(t, open);
        if (cl === -1) continue;
        let best = null;
        for (let k = 0; k < classes.length; k++) {
            const c = classes[k];
            if (c.open < off && off < c.close && (!best || c.open > best.open)) best = c;
        }
        const ps = topSplit(t.slice(open + 1, cl), ",");
        const params = [];
        for (let k = 0; k < ps.length; k++) {
            const p = ps[k];
            const ci = p.indexOf(":");
            params.push({
                sh: ci !== -1 ? dtsShape(p.slice(ci + 1), alias, 0) : new Set(),
                rest: /^\s*\.\.\./.test(p),
            });
        }
        const d = { name, cls: best ? best.name : "", params };
        decls.push(d);
        let arr = byName.get(name);
        if (!arr) { arr = []; byName.set(name, arr); }
        arr.push(d);
    }
    return { decls, byName };
}

function cParamName(params, ai) {
    const parts = topSplit(params, ",");
    if (ai > parts.length) return "";
    const p = trim(parts[ai - 1]).replace(/\s*(\[[^\]]*\])?\s*$/, "");
    const m = /[A-Za-z_][A-Za-z0-9_]*$/.exec(p);
    return m ? m[0] : "";
}

function tokHit(s, tok) {
    if (tok[0] === "A") {
        const re = new RegExp(`argv\\s*\\[\\s*${ereEsc(tok.slice(1))}\\s*\\]`, "g");
        let m;
        while ((m = re.exec(s)) !== null) if (wb(s, m.index)) return true;
        return false;
    }
    return usesVar(s, tok.slice(1), WORD_STR + ".>", false);
}

const RE_SH_LEN = /"length"|JS_ATOM_length|js_get_length[A-Za-z0-9_]*\s*\(|JS_GetLength\s*\(/g;
function shapeLen(raw, ranges) {
    const sc = scan(raw, RE_SH_LEN);
    for (let i = 0; i < sc.n; i++) {
        const m = sc.match[i];
        if (/^(JS_ATOM|js_get|JS_Get)/.test(m) && !wb(raw, sc.pos[i])) continue;
        if (m === "JS_ATOM_length" && iw(ch(raw, sc.pos[i] + m.length))) continue;
        let inside = false;
        for (let j = 0; j < ranges.length; j++) if (ranges[j][0] < sc.pos[i] && sc.pos[i] < ranges[j][1]) inside = true;
        if (!inside) return true;
    }
    return false;
}

const RE_SF_ITER = /Symbol_iterator|Symbol\.iterator|(^|[^A-Za-z0-9_])JS_GetIterator[A-Za-z0-9_]*\s*\(|"next"/;
const RE_SF_ISARR = /if\s*\(\s*(!\s*)?JS_IsArray\s*\(/g;
const RE_SF_GATE_CHK = /(^|[^A-Za-z0-9_])(JS_IsArray|JS_GetFastArray[A-Za-z0-9_]*|JS_GetTypedArray[A-Za-z0-9_]*|JS_GetArrayBuffer)\s*\(|_typed_kind[A-Za-z0-9_]*\s*\(/;
const RE_SF_THROW = /JS_ThrowTypeError\s*\(/g;
const RE_SF_CALL = /([A-Za-z_][A-Za-z0-9_]*)\s*\(/g;
const RE_SF_SKIP_FILE = /^src\/(parser|vm|object|runtime|serialize|builtins|mm)\/|^src\/libregexp/;

function path3(p) {
    const a = p.split("/");
    return a.length > 2 ? `${a[0]}/${a[1]}/${a[2]}` : `${a[0]}/${a[1] || ""}`;
}

function shapeFlow(e, tok, depth) {
    const key = `${e.file}\0${e.open}\0${tok}`;
    const cached = jctx.sfCache.get(key);
    if (cached) return cached;
    const res = { iter: false, arr: false, gate: "" };
    jctx.sfCache.set(key, res);
    const f = e.file;
    const code = fnText(e, true);
    const raw = jraw(f).slice(e.open, e.close + 1);
    if (RE_SF_ITER.test(raw)) res.iter = true;
    const ranges = [];
    if (code.indexOf("JS_IsArray") !== -1) {
        const sc = scan(code, RE_SF_ISARR);
        for (let i = 0; i < sc.n; i++) {
            if (!wb(code, sc.pos[i])) continue;
            const op0 = code.indexOf("(", sc.pos[i]);
            const cp = closeParen(code, op0);
            if (cp === -1) continue;
            let j = cp + 1;
            while (j < code.length && /\s/.test(code[j])) j++;
            const op = code.indexOf("(", sc.pos[i] + 2);
            const cond = code.slice(op + 1, cp).replace(/^\s*!?\s*JS_IsArray/, "");
            const neg = /\(\s*!/.test(sc.match[i]) || /^\s*\([^()]*\)\s*(<=\s*0|==\s*0|<\s*1)\s*$/.test(cond);
            let a = cp;
            let b = code[j] === "{" ? braceEnd(code, j) : code.indexOf(";", cp);
            if (neg && b >= 0 && /(^|[^A-Za-z0-9_])(return|goto)($|[^A-Za-z0-9_])/.test(code.slice(j, b + 1))) {
                a = b;
                b = code.length;
            }
            if (b >= 0) ranges.push([a, b]);
        }
    }
    if (shapeLen(raw, ranges)) res.arr = true;
    if (RE_SF_GATE_CHK.test(code) && raw.indexOf("JS_ThrowTypeError") !== -1) {
        const sc = scan(raw, RE_SF_THROW);
        let pre = -1;
        for (let i = 0; i < sc.n && !res.gate; i++) {
            if (sc.pos[i] < pre || !wb(raw, sc.pos[i])) continue;
            const he = sc.pos[i] + sc.match[i].length;
            let semi = raw.indexOf(";", he);
            if (semi === -1) semi = raw.length;
            for (let q1 = raw.indexOf('"', he); q1 !== -1 && q1 < semi; q1 = raw.indexOf('"', q1 + 1)) {
                const q2 = raw.indexOf('"', q1 + 1);
                if (q2 === -1) break;
                const msg = raw.slice(q1 + 1, q2);
                if (!/(^|[^A-Za-z0-9_])(array|Array|iterable)($|[^A-Za-z0-9_])/.test(msg)) continue;
                pre = q2 + 1;
                if (msg.indexOf("detached") === -1) res.gate = e.name;
                break;
            }
        }
    }
    const toks = [tok];
    const rhs = tok[0] === "A" ? `argv\\s*\\[\\s*${ereEsc(tok.slice(1))}\\s*\\]` : ereEsc(tok.slice(1));
    if (code.indexOf(tok[0] === "A" ? "argv" : tok.slice(1)) !== -1) {
        const are = new RegExp(`([A-Za-z_][A-Za-z0-9_]*)\\s*=\\s*(?:[^;=]*\\?\\s*)?(?:${rhs})\\s*[;:]`, "g");
        let am;
        while ((am = are.exec(code)) !== null) {
            if (!inSet(pc(code, am.index), WORD_STR + ".>")) toks.push("P" + am[1]);
        }
    }
    if (depth > 0) {
        const sc = scan(code, RE_SF_CALL);
        const idx = fnIndex();
        const pfx = path3(f);
        for (let i = 0; i < sc.n; i++) {
            if (inSet(pc(code, sc.pos[i]), WORD_STR + ".>")) continue;
            const name = sc.match[i].replace(/\s*\($/, "");
            if (/^(if|for|while|switch|return|sizeof)$/.test(name) || name === e.name || name.startsWith("JS_")) continue;
            const defsRaw = idx.get(name);
            if (!defsRaw) continue;
            const defs = Array.isArray(defsRaw) ? defsRaw : [defsRaw];
            const op = sc.pos[i] + sc.match[i].length - 1;
            const cp = closeParen(code, op);
            if (cp === -1) continue;
            const args = topSplit(code.slice(op + 1, cp), ",");
            let ai = 0;
            for (let k = 0; k < args.length && !ai; k++) {
                for (let x = 0; x < toks.length; x++) if (tokHit(args[k], toks[x])) { ai = k + 1; break; }
            }
            if (!ai) continue;
            let pick = null;
            for (let k = 0; k < defs.length; k++) if (!RE_SF_SKIP_FILE.test(defs[k].file) && defs[k].file === f) { pick = defs[k]; break; }
            if (!pick) for (let k = 0; k < defs.length; k++) if (!RE_SF_SKIP_FILE.test(defs[k].file) && path3(defs[k].file) === pfx) { pick = defs[k]; break; }
            if (!pick) for (let k = 0; k < defs.length; k++) if (!RE_SF_SKIP_FILE.test(defs[k].file)) { pick = defs[k]; break; }
            if (!pick) continue;
            const pn = cParamName(pick.params, ai);
            if (!pn) continue;
            let inA = false;
            for (let k = 0; k < ranges.length; k++) if (ranges[k][0] < sc.pos[i] && sc.pos[i] < ranges[k][1]) inA = true;
            const sub = shapeFlow(pick, "P" + pn, depth - 1);
            if (!inA) {
                if (sub.iter) res.iter = true;
                if (sub.arr) res.arr = true;
                if (!res.gate) res.gate = sub.gate;
            }
        }
    }
    return res;
}

function kebab(s) {
    return s.replace(/([a-z0-9])([A-Z])/g, "$1-$2").replace(/([A-Z])([A-Z][a-z])/g, "$1-$2").toLowerCase();
}

const RE_C10_DEF = /JS_CFUNC_(?:MAGIC_)?DEF\s*\(\s*"([^"]+)"\s*,\s*[0-9]+\s*,\s*([A-Za-z_][A-Za-z0-9_]*)/g;
const RE_C10_CTOR = /([A-Za-z_][A-Za-z0-9_]*)\s*,\s*"([A-Za-z_$][A-Za-z0-9_$]*)"\s*[,)]/g;
const RE_C10_MACRO = /^[ \t]*#[ \t]*define[ \t]+([A-Za-z0-9_]+)\(([A-Za-z0-9_]+),\s*([A-Za-z0-9_]+)\)/;

function j_C10() {
    const types = new Map();
    const mods = new Map();
    const modOrder = [];
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        if (/^src\/types\/.*\.d\.ts$/.test(p)) aliasInto(mask(jraw(p), 1), types);
        const mm = /^src\/modules\/([^/]+)\/(.+)$/.exec(p);
        if (!mm) continue;
        const m = mm[1], rest = mm[2];
        let info = mods.get(m);
        if (!info) { info = { dts: "", cs: [] }; mods.set(m, info); modOrder.push(m); }
        if (rest === `${m}.d.ts`) info.dts = p;
        else if (rest.endsWith(".c")) info.cs.push(p);
    }
    for (let a = 0; a < modOrder.length; a++) {
        const mod = modOrder[a];
        const info = mods.get(mod);
        if (!info.dts || !info.cs.length) continue;
        const t = mask(jraw(info.dts), 1);
        const alias = new Map(types);
        aliasInto(t, alias);
        const { decls, byName } = dtsScan(t, alias);
        let anyShape = false;
        for (let i = 0; i < decls.length && !anyShape; i++) {
            for (let k = 0; k < decls[i].params.length; k++) {
                if (decls[i].params[k].sh.size > 0 && !decls[i].params[k].rest) { anyShape = true; break; }
            }
        }
        if (!anyShape) continue;
        const bindings = [];
        for (let j = 0; j < info.cs.length; j++) {
            const f = info.cs[j];
            const raw = jraw(f);
            if (!/JS_CFUNC_|ctor|constructor/.test(raw)) continue;
            RE_C10_DEF.lastIndex = 0;
            let m;
            while ((m = RE_C10_DEF.exec(raw)) !== null) {
                if (!wb(raw, m.index)) continue;
                bindings.push({ file: f, idx: m.index, name: m[1], fn: m[2], cls: "", ctor: false });
            }
            RE_C10_CTOR.lastIndex = 0;
            while ((m = RE_C10_CTOR.exec(raw)) !== null) {
                if (!/.(ctor|constructor)/.test(m[1]) || !wb(raw, m.index)) continue;
                bindings.push({ file: f, idx: m.index, name: "constructor", fn: m[1], cls: m[2], ctor: true });
            }
            if (raw.indexOf("##") === -1) continue;
            const lines = raw.split("\n");
            for (let i = 0; i < lines.length; i++) {
                const dm = RE_C10_MACRO.exec(lines[i]);
                if (!dm) continue;
                let body = lines[i].slice(dm[0].length);
                while (lines[i].endsWith("\\") && i + 1 < lines.length) { i++; body += "\n" + lines[i]; }
                const mname = dm[1], p1 = dm[2], p2 = dm[3];
                const sm = new RegExp(`(^|[^A-Za-z0-9_])${ereEsc(p1)}\\s*##\\s*([A-Za-z0-9_]*(?:ctor|constructor)[A-Za-z0-9_]*)`).exec(body);
                if (!sm || !new RegExp(`(^|[^A-Za-z0-9_])${ereEsc(p2)}($|[^A-Za-z0-9_])`).test(body)) continue;
                const callRe = new RegExp(`${ereEsc(mname)}\\s*\\(\\s*([A-Za-z0-9_]+)\\s*,\\s*"([A-Za-z_$][A-Za-z0-9_$]*)"\\s*\\)`, "g");
                let cm;
                while ((cm = callRe.exec(raw)) !== null) {
                    if (!wb(raw, cm.index)) continue;
                    bindings.push({ file: f, idx: cm.index, name: "constructor", fn: cm[1] + sm[2], cls: cm[2], ctor: true });
                }
            }
        }
        for (let b = 0; b < bindings.length; b++) {
            const bi = bindings[b];
            const list = byName.get(bi.name) || [];
            const all = [];
            for (let q = 0; q < list.length; q++) if (!bi.ctor || list[q].cls === bi.cls) all.push(list[q]);
            const cand = [];
            for (let i = 0; i < all.length; i++) {
                const d = all[i];
                if (/^(if|for|while|switch|return|new|typeof|keyof|function)$/.test(d.name)) continue;
                for (let k = 0; k < d.params.length; k++) {
                    if (d.params[k].sh.size > 0 && !d.params[k].rest) cand.push({ d, k });
                }
            }
            if (!cand.length) continue;
            const stem = bi.file.replace(/^.*\//, "").replace(/\.c$/, "").replace(/_/g, "-");
            const narrow = [];
            for (let i = 0; i < all.length; i++) {
                if (!all[i].cls) continue;
                const kb = kebab(all[i].cls);
                if (stem === kb || stem.endsWith("-" + kb)) narrow.push(all[i]);
            }
            jfns(bi.file);
            const e = fnDef(bi.file, bi.fn);
            if (!e) continue;
            const seenK = new Set();
            const pool = narrow.length ? narrow : all;
            for (let i = 0; i < cand.length; i++) {
                const kk = cand[i].k;
                if (seenK.has(kk)) continue;
                seenK.add(kk);
                const shapes = new Set();
                for (let j = i; j < cand.length; j++) {
                    if (cand[j].k !== kk) continue;
                    for (const s of cand[j].d.params[kk].sh) shapes.add(s);
                }
                const ok = [];
                for (const s of shapes) {
                    let allHave = true;
                    for (let j = 0; j < pool.length; j++) {
                        if (!(kk < pool[j].params.length && pool[j].params[kk].sh.has(s))) { allHave = false; break; }
                    }
                    if (allHave) ok.push(s);
                }
                if (!ok.length) continue;
                const sf = shapeFlow(e, "A" + kk, 5);
                const miss = ok.filter((s) => (s === "Iterable" ? !sf.iter : !sf.arr)).join("|");
                if (miss && sf.gate) {
                    const clsname = narrow.length === 1 ? narrow[0].cls : cand[0].d.cls;
                    emitAt("C10", bi.file, bi.idx, `${mod}: ${clsname ? clsname + "." : ""}${bi.name} param ${kk + 1} typed ${miss} -> ${bi.fn}, rejected by ${sf.gate}`);
                }
            }
        }
    }
}

// ---- metrics ----
function wordCount(t, w) {
    let c = 0, off = 0;
    while (true) {
        const p = t.indexOf(w, off);
        if (p === -1) break;
        off = p + 1;
        if (wb(t, p) && !iw(ch(t, p + w.length))) c++;
    }
    return c;
}

const RE_MET_FN = /(^|\n)[ \t]*(static\s+)?(async\s+)?(function\s+)?[A-Za-z_$][A-Za-z0-9_$]*\s*(<[^>]*>)?\s*\(/g;

export function metrics() {
    jctx.metricsList = [];
    jctx.mfHave = false;
    jctx.mfSync = 0;
    jctx.mfAsync = 0;
    for (let i = 0; i < jctx.files.length; i++) {
        const p = jctx.files[i];
        const mm = /^src\/modules\/([^/]+)\//.exec(p);
        if (!mm) continue;
        const name = mm[1];
        if (p !== `src/modules/${name}/${name}.d.ts`) continue;
        const t = mask(jraw(p), 1);
        const a = wordCount(t, "any");
        const o = wordCount(t, "object");
        if (a + o) jctx.metricsList.push({ name, any: a, obj: o });
        if (name !== "file") continue;
        jctx.mfHave = true;
        const sc = scan(t, RE_MET_FN);
        for (let k = 0; k < sc.n; k++) {
            const off = sc.pos[k] + sc.match[k].length - 1;
            let d = 0, j;
            for (j = off; j < t.length; j++) {
                if (t[j] === "(") d++;
                else if (t[j] === ")" && --d === 0) break;
            }
            const ret = t.slice(j + 1, j + 200);
            const rm = /^\s*:\s*([^;{]*)/.exec(ret);
            if (!rm) continue;
            if (/^(Promise($|[^A-Za-z0-9_])|AsyncIterable)/.test(trim(rm[1]))) jctx.mfAsync++;
            else jctx.mfSync++;
        }
    }
}

const JOIN_FNS = {
    B01: j_B01, B02: j_B02, C01: j_C01, D01: j_D01, E01: j_E01,
    E03: j_E03, E07: j_E07, F07b: j_F07b, H01: j_H01, H02: j_H02,
    F09: j_F09, F26: j_F26, A24: j_A24, C09: j_C09, C10: j_C10,
};

function joinWanted(id) {
    if (jctx.isWanted(id)) return true;
    if (id === "C01") return jctx.isWanted("C02") || jctx.isWanted("C03");
    if (id === "E01") return jctx.isWanted("E02");
    if (id === "E03") return jctx.isWanted("E06") || jctx.isWanted("E09") || jctx.isWanted("E08");
    return false;
}

export function runJoins(ids) {
    for (let i = 0; i < ids.length; i++) {
        const id = ids[i];
        if (!joinWanted(id)) continue;
        const t0 = posix.now();
        JOIN_FNS[id]();
        jctx.jtime.set(id, (jctx.jtime.get(id) || 0) + (posix.now() - t0));
        if (!jctx.memMode && id === "A24") {
            jctx.codeCache.clear();
        }
    }
}
