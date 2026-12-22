// tests/lib/inputaudit.js -- the d.ts type of a byte, string or number parameter is the whole accepted set.
//
// sigfuzz.js varies one argument of a valid baseline call. This audit does the same with values the declared type does
// NOT include and reports every call that is accepted instead of refused: a native that ToString/ToNumber-coerces
// (null, undefined, {} become "null", "undefined", "[object Object]", a string becomes a number, a fraction a count)
// MACs, hashes or sizes something the caller never named. Scope per parameter (and per field of an options bag):
//   - bytes shaped (ByteSource, BufferSource, AllowSharedBufferSource ...): every value outside the declared classes, and the
//     other typed-array classes, DataView, ArrayBuffer and SharedArrayBuffer unless the type names them;
//   - string: every non-string; number: strings, null, booleans, objects, bigint, NaN, +-Infinity; a numeric
//     literal union (2048 | 3072 | 4096): every other number.
// A call must throw (TypeError or RangeError); returning (or resolving) is a divergence, any other error class is
// reported apart ("late": the value was coerced and a later check refused it).
import { splitTop } from "./dtsparse.js";
import { fuzzModule, contractOf, kindsOf } from "./sigfuzz.js";

const TYPED = ["Uint8Array", "Int8Array", "Uint8ClampedArray", "Uint16Array", "Int16Array", "Uint32Array", "Int32Array",
    "Float32Array", "Float64Array", "BigInt64Array", "BigUint64Array"];
const VIEW_CLASSES = new Set([...TYPED, "DataView", "ArrayBuffer", "SharedArrayBuffer"]);

function shape(type, d, S, depth = 0) {
    type = type.trim().replace(/^\(([\s\S]*)\)$/, "$1").trim();
    if (depth > 8) { S.other = true; return S; }
    for (const t of splitTop(type, "|")) {
        if (t === "string") S.str = true;
        else if (t === "number") S.num = true;
        else if (t === "bigint") S.big = true;
        else if (t === "boolean" || t === "true" || t === "false") S.bool = true;
        else if (t === "undefined" || t === "void") S.undef = true;
        else if (t === "null") S.nul = true;
        else if (/^"[^"]*"$/.test(t)) S.lit.push(t.slice(1, -1));
        else if (/^-?\d+(\.\d+)?$/.test(t)) S.litn.push(+t);
        else if (VIEW_CLASSES.has(t)) S.view.add(t);
        else if (t === "ArrayBufferView") { for (const c of TYPED) S.view.add(c); S.view.add("DataView"); }
        else if (t === "never") continue;
        else if (d.aliases[t]) shape(d.aliases[t], d, S, depth + 1);
        else S.other = true;
    }
    return S;
}
const newShape = () => ({ str: false, num: false, big: false, bool: false, undef: false, nul: false, lit: [], litn: [], view: new Set(), other: false });
export function shapeOf(type) { return shape(type, contractOf(), newShape()); }

function fieldsOfType(type) {
    const out = [];
    const d = contractOf();
    for (const part of splitTop(type.trim(), "&")) {
        const name = part.trim().replace(/<[\s\S]*>$/, "");
        if (d.interfaces[name]) {
            for (const m of d.interfaces[name]) if (m.kind === "prop") out.push({ name: m.name, type: m.type, optional: !!m.opt });
            continue;
        }
        const k = kindsOf(part);
        if (k.length === 1 && k[0].k === "obj") for (const f of k[0].fields || []) out.push(f);
    }
    return out;
}

const revoked = () => { const r = Proxy.revocable({}, {}); r.revoke(); return r.proxy; };
const sab = () => { try { return new SharedArrayBuffer(8); } catch (e) { return null; } };

function badValues(S, optional, n) {
    const out = [];
    const add = (name, make) => out.push([name, make]);
    const bytesy = S.view.size > 0;
    const textual = S.str || bytesy;
    if (!(optional || S.undef)) add("undefined", () => undefined);
    if (!S.nul && !optional) add("null", () => null);
    if (!S.bool) { add("true", () => true); add("false", () => false); }
    if (!S.num) { add("5", () => 5); add("NaN", () => NaN); }
    if (!S.big) add("1n", () => 1n);
    add("Symbol()", () => Symbol("s"));
    add("function", () => () => 1);
    add("{}", () => ({}));
    add("[]", () => []);
    add("[5]", () => [5]);
    const word = S.lit.length ? S.lit[0] : "abc";
    add("{toString}", () => ({ toString() { return word; } }));
    add("{valueOf}", () => ({ valueOf() { return S.litn.length ? S.litn[0] : 5; } }));
    add("Proxy", () => new Proxy({}, {}));
    add("revoked Proxy", revoked);
    add("Date", () => new Date(0));
    if (textual || S.num) {
        if (!S.str && S.lit.length === 0) add("'5'", () => "5");
    }
    if (S.num || S.litn.length) {
        add("NaN", () => NaN); add("Infinity", () => Infinity); add("-Infinity", () => -Infinity);
        if (!S.str) { add("''", () => ""); add("'abc'", () => "abc"); }
        if (S.litn.length) {
            add("1.5", () => 1.5);
            const lo = Math.min(...S.litn);
            add(lo + ".5", () => lo + 0.5);
            for (const n of [0, -1]) if (!S.litn.includes(n)) add(String(n), () => n);
            for (const n of S.litn) add("'" + n + "'", () => String(n));
        }
    }
    if (S.lit.length && !S.str) { add("''", () => ""); add("'abc'", () => "abc"); add("'5'", () => "5"); }
    if (bytesy || S.str) {
        for (const c of TYPED) if (!S.view.has(c)) add(c + "(" + n + ")", () => new globalThis[c](Math.max(1, Math.floor(n / globalThis[c].BYTES_PER_ELEMENT))));
        if (!S.view.has("DataView")) add("DataView", () => new DataView(new ArrayBuffer(n)));
        if (!S.view.has("ArrayBuffer")) add("ArrayBuffer", () => new ArrayBuffer(n));
        if (!S.view.has("SharedArrayBuffer") && sab()) add("SharedArrayBuffer", () => new SharedArrayBuffer(n));
        if (!S.str) add("string(" + n + ")", () => "a".repeat(n));
    }
    if (!bytesy && !S.str && S.num) add("Uint8Array", () => new Uint8Array(4));
    const seen = new Set();
    return out.filter(([n]) => (seen.has(n) ? false : (seen.add(n), true)));
}

const settle = async (thunk) => {
    let timer, r;
    try { r = thunk(); } catch (e) { return { e, sync: true }; }
    try {
        if (r !== null && (typeof r === "object" || typeof r === "function") && typeof r.then === "function")
            r = await Promise.race([r, new Promise((res, rej) => { timer = setTimeout(() => rej(new Error("audit timeout")), 20000); })]);
        return { v: r };
    } catch (e) { return { e, sync: false }; } finally { clearTimeout(timer); }
};

function overloadsOf(modName, label) {
    const d = contractOf().modules[modName];
    if (!d) return [];
    if (!/[#.]/.test(label)) return d.functions[label] || [];
    const [o, m] = label.split(/[#.]/);
    const hash = label.includes("#");
    if (d.objects[o]) return d.objects[o].filter((x) => x.kind === "method" && x.name === m);
    const cls = d.classes[o];
    if (!cls) return [];
    return cls.members.filter((x) => x.kind === "method" && x.name === (hash && m === "new" ? "constructor" : m));
}

function unionParams(overloads, fallback) {
    if (overloads.length < 2) return fallback;
    const n = Math.max(...overloads.map((o) => o.params.length));
    const out = [];
    for (let i = 0; i < n; i++) {
        const ps = overloads.map((o) => o.params[i]).filter(Boolean);
        const missing = overloads.some((o) => !o.params[i]);
        out.push({ name: ps[0].name, type: ps.map((p) => "(" + p.type + ")").join(" | "), optional: missing || ps.some((p) => p.optional), rest: ps[0].rest });
    }
    return out;
}

export function makeAudit({ skip, base, include, promiseSync } = {}) {
    const stats = { calls: 0 };
    const rows = { accepted: [], late: [], unnamed: [], unauditable: [], rejected: [], audited: 0 };
    const seen = new Set();
    return {
        stats, rows, skip, base, include,
        async run(c) {
            const { modName, label, fn, base: args, fresh, isNew } = c;
            const target = `dyna:${modName} ${label}`;
            if (seen.has(target)) return { calls: 0, reached: 1, fails: [] };
            seen.add(target);
            const ovs = overloadsOf(modName, label);
            const params = unionParams(ovs, c.params);
            const asyncRet = ovs.length > 0 && ovs.every((o) => /^Promise</.test(o.ret || ""));
            const attempt = async (a) => {
                const self = isNew ? undefined : await fresh();
                stats.calls++;
                return settle(() => (isNew ? new fn(...a) : fn.apply(self, a)));
            };
            const close = (r) => { try { if (r && r.v && typeof r.v.close === "function") r.v.close(); } catch (e) { } };
            const good = await attempt(args.slice());
            close(good);
            if (good.e) { rows.unauditable.push(`${target}: baseline refused (${good.e && good.e.message})`); return { calls: 1, reached: 0, fails: [] }; }
            let reached = 1;
            const check = async (where, pname, vname, a) => {
                const r = await attempt(a);
                if (!r.e) {
                    close(r);
                    rows.accepted.push(`${target} ${where} (${pname}) <- ${vname}`);
                    return;
                }
                reached++;
                const e = r.e;
                if (!(e instanceof TypeError || e instanceof RangeError)) {
                    rows.late.push(`${target} ${where} (${pname}) <- ${vname}: ${e && e.name}: ${e && e.message}`);
                    return;
                }
                if (asyncRet && promiseSync && promiseSync.test(label) && !r.sync)
                    rows.rejected.push(`${target} ${where} (${pname}) <- ${vname}: rejected, not thrown: ${e.message}`);
                const msg = String(e.message).toLowerCase(), leaf = pname.split(".").pop().toLowerCase();
                const parts = label.toLowerCase().split(/[#.]/);
                if (!(msg.includes(leaf) || parts.some((x) => x !== "new" && msg.includes(x)) || msg.includes(label.toLowerCase())))
                    rows.unnamed.push(`${target} ${where} (${pname}) <- ${vname}: ${msg}`);
            };
            const lenOf = (v) => (ArrayBuffer.isView(v) || v instanceof ArrayBuffer ? v.byteLength : typeof v === "string" ? v.length : 4);
            for (let i = 0; i < params.length; i++) {
                const p = params[i];
                const optional = !!(p.optional || p.rest);
                const S = shapeOf(p.type);
                const fields = fieldsOfType(p.type);
                if (!S.other && (S.str || S.num || S.view.size || S.litn.length)) {
                    rows.audited++;
                    for (const [vname, make] of badValues(S, optional, lenOf(args[i]))) {
                        const a = args.slice();
                        a[i] = make();
                        await check("arg " + i, p.name, vname, a);
                    }
                }
                if (S.other || !(S.str || S.num || S.view.size)) {
                    for (const f of fields) {
                        const fS = shapeOf(f.type);
                        if (fS.other || !(fS.str || fS.num || fS.view.size || fS.litn.length)) continue;
                        rows.audited++;
                        const own0 = args[i] && typeof args[i] === "object" && !ArrayBuffer.isView(args[i]) ? args[i] : {};
                        for (const [vname, make] of badValues(fS, f.optional, lenOf(own0[f.name]))) {
                            const a = args.slice();
                            a[i] = { ...own0, [f.name]: make() };
                            await check("arg " + i + "." + f.name, p.name + "." + f.name, vname, a);
                        }
                    }
                }
            }
            return { calls: stats.calls, reached, fails: [] };
        },
    };
}

export async function auditModule(modName, opts = {}) {
    const audit = makeAudit(opts);
    const r = await fuzzModule(modName, { audit });
    return { audit, r };
}

export const AUDIT_ARGON = { iterations: 1, memory: 8, parallelism: 1, hashLen: 16 };
// tty.open needs a terminal path: a child that names its pty and waits. closeAuditFixtures() ends every such child.
const held = [];
async function ptyPath() {
    const { spawn } = await import("dyna:pty");
    const p = await spawn("sh", { args: ["-c", "tty; exec sleep 600"] });
    held.push(p);
    let out = "";
    while (!out.includes("\n")) {
        const { value, done } = await p.next();
        if (done) throw new Error("inputaudit: no terminal path, got " + out);
        out += new TextDecoder().decode(value);
    }
    return out.trim();
}
export async function closeAuditFixtures() {
    for (const p of held.splice(0)) await p.close();
}
// A 1x1 RGBA PNG. Prompt baselines run in line mode on empty answer lines piped to fd 0 once: every prompt has a
// default, and the prompt reader remembers end of input, so the pipe must be in place before the first prompt reads.
const PNG_1X1 = () => Uint8Array.from(atob("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg=="), (c) => c.charCodeAt(0));
let piped = false;
async function lines(options) {
    if (!piped) {
        piped = true;
        const posix = await import("dyna:posix");
        const [r, w] = posix.pipe();
        posix.write(w, "\n".repeat(8000));
        posix.close(w);
        posix.dup2(r, 0);
        posix.close(r);
    }
    return [{ message: "m", a11y: true, ...options }];
}
const PIXELS = () => ({ data: new Uint8Array(16), width: 2, height: 2 });
const URL_OK = "https://example.com/a";
export const TERM_BASE = {
    "term.ansi.downsample": () => [1, 4],
    "term.ansi.cursorTo": () => [1, 1],
    "term.ansi.cursorColumn": () => [1],
    "term.ansi.scroll": () => [1],
    "term.ansi.hyperlink": () => [URL_OK, { id: "i" }],
    "term.ansi.link": () => ["t", URL_OK, { id: "i" }],
    "term.keys.encodeKey": () => [{ key: "a", mods: 1 }],
    "term.keys.encodeMouse": () => [{ action: "press", button: 1, x: 1, y: 1, mods: 0 }],
    "term.tty.open": async () => [{ path: await ptyPath(), guardian: false, escapeMs: 25, maxPaste: 1024, maxString: 1024, maxWrite: 4096 }],
    "term.layout.solve": () => [{ direction: "row", gap: 1 }, { x: 0, y: 0, width: 10, height: 5 }],
    "term.image.sixel": () => [PIXELS(), { colors: 16 }],
    "term.image.cells": () => [PIXELS(), { columns: 2, rows: 1 }],
    "term.image.iterm2": () => [PNG_1X1(), { name: "a" }],
    "term.image.info": () => [PNG_1X1()],
    "term.prompt.text": () => lines({ default: "d" }),
    "term.prompt.password": () => lines({ mask: "*" }),
    "term.prompt.confirm": () => lines({ default: true }),
    "term.prompt.select": () => lines({ choices: ["a"], default: "a", rows: 5 }),
    "term.prompt.multiselect": () => lines({ choices: ["a"], default: ["a"], min: 0, max: 1 }),
    "term.prompt.search": () => lines({ choices: ["a"], default: "a" }),
    "term.prompt.number": () => lines({ default: 1, min: 0, max: 9 }),
    "term.Style#with": () => [{ fg: 1 }],
    "term.Layout#new": () => [{ id: "root", direction: "column", children: [{ id: "a", height: 1 }] }],
    "term.Layout#update": () => [10, 5],
    "term.Layout#rect": () => ["root"],
    "term.Layout#inner": () => ["root"],
    "term.TableView#new": () => [{ columns: [{ key: "a", width: 4 }] }],
    "term.TableView#move": () => [0, 1],
    "term.ListView#filter": () => [["a"], "a"],
    "term.ListView#move": () => [0],
    "term.TextBuffer#scrollBy": () => [0],
    "term.Surface#new": () => [4, 2],
    "term.Surface#fill": () => [{ x: 0, y: 0, width: 2, height: 1 }, "x", null],
    "term.Surface#text": () => [0, 0, "a", null],
    "term.Surface#paragraph": () => [{ x: 0, y: 0, width: 4, height: 2 }, "hi", null, 0],
    "term.Surface#box": () => [{ x: 0, y: 0, width: 4, height: 2 }, "t", null],
    "term.Surface#table": (c, s, ns) => [{ x: 0, y: 0, width: 4, height: 2 }, [{ a: "x" }], new ns.TableView({ columns: [{ key: "a", width: 4 }] })],
    "term.Surface#list": (c, s, ns) => [{ x: 0, y: 0, width: 4, height: 2 }, ["a"], new ns.ListView()],
    "term.Surface#view": (c, s, ns) => [{ x: 0, y: 0, width: 4, height: 2 }, new ns.TextBuffer()],
    "term.Surface#input": (c, s, ns) => [{ x: 0, y: 0, width: 4, height: 1 }, new ns.lineedit.Editor(), "> ", null],
    "term.Surface#progress": () => [{ x: 0, y: 0, width: 4, height: 1 }, 0.5, null],
    "term.Surface#spinner": () => [0, 0, 1, null],
    "term.Surface#cursor": () => [0, 0],
    "term.Screen#new": () => [4, 2],
    "term.Screen#render": (c, s, ns) => [new ns.Surface(3, 3)],
    "term.Screen#renderInto": (c, s, ns) => [new ns.Surface(3, 3), new Uint8Array(256)],
    "term.Screen#present": async (c, s, ns) => [new ns.Surface(3, 3), ns.tty.open({ path: await ptyPath(), guardian: false })],
    "term.App#new": () => [{ draw() {} }, { a11y: true }],
};

export const AUDIT_OPTS = {
    base: {
        "crypto.Argon2id.hash": () => ["pw", new Uint8Array(16).fill(1), AUDIT_ARGON],
        "crypto.Argon2id.verify": async () => { const c = await import("dyna:crypto"); return [await c.Argon2id.hash("pw", new Uint8Array(16).fill(1), { ...AUDIT_ARGON, hashLen: undefined }), "pw"]; },
        "crypto.scrypt": () => ["pw", "saltsalt", { N: 16, r: 1, p: 1, keyLen: 16 }],
        "compress.zipExtractAll": (c, s, ns) => [ns.zipPack([{ name: "a.txt", data: "A" }])],
        ...TERM_BASE,
    },
    include: { "crypto.RSA.generate": 1, "crypto.Argon2id.hash": 1, "crypto.Argon2id.verify": 1, "crypto.scrypt": 1, "compress.zipExtractAll": 1 },
    promiseSync: /^(Bcrypt|Argon2id|PBKDF2|Scrypt)/,
};

export async function auditRows(mod, a) {
    try { return (await auditModule(mod, AUDIT_OPTS)).audit.rows; }
    catch (e) { if (/not in this build|unknown module|Cannot find/i.test(String(e && e.message))) a.skip("dyna:" + mod + " is not in this build"); throw e; }
}
