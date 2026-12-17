// library: imported by tools/js/fnrec.js, tools/js/fndeps.js, tools/js/fnkey-selftest.js and tools/coverage-map.js
// tools/js/fnkey.js -- content keys at function level (CLAUDE.md rule 37a). Pure functions, no I/O: tools/js/fnrec.js and
// tools/coverage-map.js feed them file text; tools/js/fnkey-selftest.js is the oracle.
//
// splitC cuts a C source into function definitions ("units": signature + body, comments dropped, blanks collapsed) and
// the residue (everything else: macros, types, tables, prototypes, file-scope code). Every #include/#define/#undef line
// is residue wherever it stands. Braces are matched per preprocessor branch (#else restarts from the depth at #if); a
// file whose braces do not balance is all residue (ok=false). A unit carries the number of preprocessor lines before it,
// so moving one across a function moves its key. verifyRanges checks the cut against the compiler's function ranges and
// demotes a whole file that disagrees.

export const TOP_DIRS = new Set(["src", "tests", "tools", "third_party", "examples"]);
export const CORE_RE = /^src\/(?:parser|vm|object|runtime|mm)\/|^src\/libregexp\.[ch]$/;

const NOT_NAME = new Set(["if", "for", "while", "switch", "return", "sizeof", "_Static_assert", "static_assert", "defined"]);
const ATTR = new Set(["__attribute__", "__attribute", "__declspec", "_Alignas"]);

function isIdStart(c) { return (c >= "a" && c <= "z") || (c >= "A" && c <= "Z") || c === "_"; }
function isId(c) { return isIdStart(c) || (c >= "0" && c <= "9"); }

export function tokenize(text) {
    const toks = [];
    let i = 0, line = 1, bol = true, space = false;
    const n = text.length;
    const push = (t, start, extra) => { toks.push({ t, line: start, sp: space, ...extra }); space = false; };
    while (i < n) {
        const c = text[i];
        if (c === "\n") { line++; i++; bol = true; space = true; continue; }
        if (c === " " || c === "\t" || c === "\r" || c === "\f" || c === "\v") { i++; space = true; continue; }
        if (c === "\\" && text[i + 1] === "\n") { i += 2; line++; space = true; continue; }
        if (c === "/" && text[i + 1] === "/") { while (i < n && text[i] !== "\n") { if (text[i] === "\\" && text[i + 1] === "\n") { i++; line++; } i++; } space = true; continue; }
        if (c === "/" && text[i + 1] === "*") {
            const e = text.indexOf("*/", i + 2);
            const stop = e < 0 ? n : e + 2;
            for (let k = i; k < stop; k++) if (text[k] === "\n") line++;
            i = stop; space = true; continue;
        }
        if (c === "#" && bol) {
            const start = line;
            let s = "#", quote = "";
            i++;
            while (i < n) {
                const d = text[i];
                if (d === "\\" && text[i + 1] === "\n") { i += 2; line++; s += " "; continue; }
                if (d === "\n") break;
                if (quote) {
                    if (d === "\\") { s += d + (text[i + 1] || ""); i += 2; continue; }
                    if (d === quote) quote = "";
                } else if (d === '"' || d === "'") quote = d;
                else if (d === "/" && text[i + 1] === "*") {
                    const e = text.indexOf("*/", i + 2);
                    const stop = e < 0 ? n : e + 2;
                    for (let k = i; k < stop; k++) if (text[k] === "\n") line++;
                    i = stop; s += " "; continue;
                } else if (d === "/" && text[i + 1] === "/") { while (i < n && text[i] !== "\n") i++; break; }
                s += d; i++;
            }
            const body = s.replace(/^#\s*/, "#").replace(/\s+$/, "");
            const m = /^#([a-z_]+)/.exec(body);
            toks.push({ t: body, line: start, sp: true, pp: m ? m[1] : "" });
            space = true;
            continue;
        }
        bol = false;
        const start = line;
        if (c === '"' || c === "'") {
            let k = i + 1;
            while (k < n && text[k] !== c) { if (text[k] === "\\") { if (text[k + 1] === "\n") line++; k++; } else if (text[k] === "\n") break; k++; }
            push(text.slice(i, k + 1), start);
            i = k + 1;
            continue;
        }
        if (isId(c)) {
            let k = i + 1;
            while (k < n && (isId(text[k]) || (text[k] === "." && c >= "0" && c <= "9"))) k++;
            push(text.slice(i, k), start);
            i = k;
            continue;
        }
        push(c, start);
        i++;
    }
    return toks;
}

function join(toks) {
    let s = "";
    for (const k of toks) s += (k.pp !== undefined ? "\n" + k.t + "\n" : (k.sp && s ? " " : "") + k.t);
    return s;
}

export function declInfo(decl) {
    const d = [];
    for (let i = 0; i < decl.length; i++) {
        const t = decl[i].t;
        if (decl[i].pp !== undefined) continue;
        if (ATTR.has(t) && decl[i + 1] && decl[i + 1].t === "(") {
            let depth = 0, k = i + 1;
            for (; k < decl.length; k++) { if (decl[k].t === "(") depth++; else if (decl[k].t === ")" && --depth === 0) break; }
            i = k;
            continue;
        }
        d.push(t);
    }
    if (!d.length || d[0] === "typedef") return null;
    let depth = 0, groups = 0;
    for (const t of d) {
        if (t === "(") { if (depth === 0) groups++; depth++; }
        else if (t === ")") depth--;
        else if (t === "=" && depth === 0) return null;
    }
    let last = d.length - 1;
    while (last >= 0 && isIdStart(d[last][0])) last--;
    if (d[last] !== ")") return null;
    let open = last;
    for (depth = 0; open >= 0; open--) { if (d[open] === ")") depth++; else if (d[open] === "(" && --depth === 0) break; }
    const name = d[open - 1];
    if (open < 1 || !isIdStart(name[0]) || NOT_NAME.has(name)) return null;
    let at = open - 2;
    while (at >= 0 && (d[at] === "static" || d[at] === "inline" || d[at] === "extern" || d[at] === "_Noreturn")) at--;
    if (at < 0 || !(isIdStart(d[at][0]) || d[at] === "*" || d[at] === ")")) return null;
    return { name, plain: groups === 1 };
}

export function splitC(text) {
    const toks = tokenize(text);
    const units = [], residue = [];
    let depth = 0, decl = [], body = null, name = null, open = 0, bad = false, seen = 0, at = 0;
    const stack = [];
    const flushResidue = () => { for (const k of decl) residue.push(k); decl = []; };
    for (let i = 0; i < toks.length; i++) {
        const k = toks[i];
        if (k.pp !== undefined) {
            if (k.pp === "if" || k.pp === "ifdef" || k.pp === "ifndef") stack.push({ at: depth, first: null, cpp: /^#(ifdef\s+__cplusplus|if\s+defined\s*\(?\s*__cplusplus\s*\)?)\s*$/.test(k.t) });
            else if (k.pp === "elif" || k.pp === "else" || k.pp === "elifdef" || k.pp === "elifndef") {
                const f = stack[stack.length - 1];
                if (!f) bad = true;
                else { if (f.first === null) f.first = depth; depth = f.at; f.cpp = false; }
            } else if (k.pp === "endif") {
                const f = stack.pop();
                if (!f) bad = true;
                else if (f.first !== null) depth = f.first;
            }
            if (body) {
                body.push(k);
                if (k.pp === "include" || k.pp === "define" || k.pp === "undef" || k.pp === "pragma") { residue.push(k); seen++; }
            } else {
                (decl.length ? decl : residue).push(k);
                seen++;
            }
            continue;
        }
        if (stack.length && stack[stack.length - 1].cpp) { (body || (decl.length ? decl : residue)).push(k); continue; }
        if (body) {
            body.push(k);
            if (k.t === "{") depth++;
            else if (k.t === "}") {
                depth--;
                if (depth <= 0) {
                    if (depth < 0) bad = true;
                    units.push({ name, toks: body, s: open, e: k.line, at });
                    body = null;
                }
            }
            continue;
        }
        if (k.t === "{") {
            if (depth === 0) {
                const info = declInfo(decl);
                if (info !== null) {
                    name = info.name;
                    for (const x of decl) if (!info.plain || x.pp === "include" || x.pp === "define" || x.pp === "undef" || x.pp === "pragma") residue.push(x);
                    body = decl;
                    open = k.line;
                    at = seen;
                    body.push(k);
                    decl = [];
                    depth = 1;
                    continue;
                }
            }
            depth++;
            decl.push(k);
            continue;
        }
        if (k.t === "}") {
            depth--;
            decl.push(k);
            if (depth < 0) bad = true;
            if (depth === 0 && decl.length && decl[0].t === "extern") flushResidue();
            continue;
        }
        decl.push(k);
        if (k.t === ";" && depth === 0) flushResidue();
    }
    if (body) bad = true;
    flushResidue();
    if (depth !== 0 || stack.length) bad = true;
    if (bad) return { ok: false, units: new Map(), residue: join(toks), spans: [], ctor: "" };
    const out = new Map(), spans = [];
    let ctor = "";
    for (const u of units) {
        const src = "@" + u.at + " " + join(u.toks);
        if (/\b(__)?(constructor|destructor)(__)?\b/.test(src.slice(0, src.indexOf("{")))) ctor += src + "\n";
        out.set(u.name, (out.get(u.name) || "") + src + "\n");
        spans.push({ name: u.name, s: u.s, e: u.e });
    }
    return { ok: true, units: out, residue: join(residue), spans, ctor };
}

export function verifyRanges(split, ranges) {
    for (const r of ranges) {
        for (const u of split.spans) {
            if (r.end < u.s || r.start > u.e) continue;
            if (r.start >= u.s && r.end <= u.e && r.name === u.name) continue;
            if (r.start === r.end && (r.start === u.s || r.start === u.e)) continue;
            return r.name + " lines " + r.start + "-" + r.end + " cross unit " + u.name + " lines " + u.s + "-" + u.e;
        }
    }
    return null;
}

export function bareName(profName) {
    const i = profName.lastIndexOf(":");
    return i < 0 ? { tu: null, name: profName } : { tu: profName.slice(0, i), name: profName.slice(i + 1) };
}

export function relativeImports(text) {
    const out = [];
    const re = /(?:\bfrom\s*|\bimport\s*\(?\s*|\bnew\s+Worker\s*\(\s*)["']((?:\.\.?\/)[^"'\n]+)["']/g;
    for (let m; (m = re.exec(text));) out.push(m[1]);
    return out;
}

export function pathLiterals(text) {
    const out = new Set();
    const re = /(["'`])((?:\\.|(?!\1)[^\\\n])*)\1/g;
    const code = text.split("\n").filter((l) => !/^\s*(\/\/|\*|\/\*)/.test(l)).join("\n");
    for (let m; (m = re.exec(code));) {
        const lit = m[2].replace(/\$\{[^}]*\}/g, "\x01");
        const whole = lit.replace(/^(\x01|\.)?\//, "").replace(/\/+$/, "");
        if (TOP_DIRS.has(whole) && lit !== "") out.add(whole);
        for (let w of lit.split(/[\s;|&()<>=,]+/)) {
            const parts = w.split("\x01");
            for (const tail of parts.slice(1)) if (tail.startsWith("/")) add(tail.slice(1));
            const cut = parts[0].search(/[*%]/);
            if (cut >= 0 || parts.length > 1) add(parts[0].slice(0, cut >= 0 ? cut : parts[0].length).replace(/[^\/]*$/, ""));
            else add(parts[0]);
        }
    }
    return [...out];
    function add(w) {
        w = w.replace(/[*%].*$/, "").replace(/^\.?\//, "").replace(/\/+$/, "");
        if (w && /^[A-Za-z0-9_.\/-]+$/.test(w) && (w.includes("/") || /\.[a-z0-9]{1,12}$/i.test(w))) out.add(w);
    }
}

const TOP = "[\"'`](?:\\.?/)?(src|tests|tools|third_party|examples)/?[\"'`]";
const WALKS = [
    new RegExp("\\b(?:readDir\\w*|walk\\w*|glob\\w*|Glob|listTree|find|grep|git)\\b[^\\n]{0,80}?" + TOP),
    new RegExp("\\b(?:const|let|var)\\s+\\w*(?:DIR|ROOT|Dir|Root|dir|root)\\w*\\s*=\\s*[^\\n;]{0,40}?" + TOP),
    /["'`]\/(src|tests|tools|third_party)\/?["'`]\s*[),;]/,
];

export function walkedTop(code) {
    for (const re of WALKS) { const m = re.exec(code); if (m) return m[1]; }
    return null;
}

export function normalizePath(p) {
    const s = [];
    for (const part of p.split("/")) {
        if (part === "" || part === ".") continue;
        if (part === "..") s.pop();
        else s.push(part);
    }
    return (p.startsWith("/") ? "/" : "") + s.join("/");
}
