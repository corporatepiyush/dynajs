// Usage: ./dynajs tools/codegraph/cg-ast.js --base N --list FILE --odir DIR --facts FILE --data DATA
// Internal parse-chunk worker run by tools/codegraph/cg-graph.js. Reads cparse --events and writes binary SyntaxTree + Graph chunk store and facts.tsv.
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { Interner } from "dyna:mmapds";
import { SyntaxTree } from "dyna:mmapds";
import {
    EDGE_ARG, EDGE_DOES, EDGE_LBODY, EDGE_LCOND,
    EDGE_REFERS_A, EDGE_REFERS_R, EDGE_REFERS_W,
    FLAG_INNER, FLAG_LOOP, FLAG_STMT,
    FLOW_WHEN_TO_AST, FLOW_WHEN_TO_EXIT,
    buildGraph, saveChunk, writeBin,
} from "./cg-store.js";

const CLEAN_RE = /[\n\r\t]/g;
const TRIM_RE = /^[ \t]+|[ \t]+$/g;
const SQUEEZE_RE = /[ \t]+/g;
const IS_ID = new Uint8Array(128);
const IS_ID0 = new Uint8Array(128);
for (let c = 65; c <= 90; c++) { IS_ID[c] = 1; IS_ID0[c] = 1; }
for (let c = 97; c <= 122; c++) { IS_ID[c] = 1; IS_ID0[c] = 1; }
for (let c = 48; c <= 57; c++) IS_ID[c] = 1;
IS_ID[95] = 1; IS_ID0[95] = 1;

function clean(s) {
    return (s.indexOf("\n") < 0 && s.indexOf("\r") < 0 && s.indexOf("\t") < 0) ? s : s.replace(CLEAN_RE, " ");
}
function trim(s) {
    const n = s.length;
    if (n === 0) return s;
    const c0 = s.charCodeAt(0), c1 = s.charCodeAt(n - 1);
    if (c0 !== 32 && c0 !== 9 && c1 !== 32 && c1 !== 9) return s;
    return s.replace(TRIM_RE, "");
}
function squeeze(s) {
    return (s.indexOf("  ") < 0 && s.indexOf("\t") < 0) ? trim(s) : trim(s.replace(SQUEEZE_RE, " "));
}
function firstident(s) {
    const m = /[A-Za-z_][A-Za-z0-9_]*/.exec(s);
    return m ? m[0] : "";
}
function pathtail(s) {
    const m = /(?:\.|->)([A-Za-z_][A-Za-z0-9_]*)$/.exec(s);
    return m ? m[1] : "";
}
function isfree(n) {
    return n === "free" || (n.length > 4 && n.slice(-4).toLowerCase() === "free");
}
function cleanName(name, safeName) {
    if (safeName) return name;
    if (name.length > 4096) name = name.slice(0, 4096);
    return clean(name);
}

function parseArgs(argv) {
    let base = 0, list = "", odir = "", facts = "", data = "", inproc = false, paths = "", preFile = "";
    const incDir = [];
    for (let i = 1; i < argv.length; i++) {
        const a = argv[i];
        if (a === "--base") base = Number(argv[++i]);
        else if (a === "--list") list = argv[++i];
        else if (a === "--odir") odir = argv[++i];
        else if (a === "--facts") facts = argv[++i];
        else if (a === "--data") data = argv[++i];
        else if (a === "--inproc") inproc = true;
        else if (a === "--paths") paths = argv[++i];
        else if (a === "--predefine") preFile = argv[++i];
        else if (a === "-I") incDir.push(argv[++i]);
    }
    return { base, list, odir, facts: facts || (odir + "/facts.tsv"), data, inproc, paths, preFile, incDir };
}

const { base: BASE, list: LIST, odir: ODIR, facts: FACTS_OUT, data: DATA, inproc: INPROC, paths: PATHS, preFile: PREFILE, incDir: INCDIR } = parseArgs(scriptArgs);

const OUTF = new file.FileWriter(FACTS_OUT, { bufferSize: 262144 });
const outFArr = new Array(256); let outFLines = 0;

let NID = 0;
function nid() {
    return ++NID + BASE;
}
function fact(row) {
    outFArr[outFLines++] = row;
    if (outFLines === 256) {
        OUTF.write(outFArr.join("\n") + "\n");
        outFLines = 0;
    }
}

const NSF = new Map();
const EVW = new Set();
const EVC = new Set();
const LALLOC = new Set();
const PRINTF = new Set();

{
    const text = file.readFile(DATA);
    const lines = text.split("\n");
    for (let i = 0; i < lines.length; i++) {
        const line = lines[i];
        if (!line) continue;
        const a = line.split("\t");
        if (a[0] === "ns") NSF.set(a[1], a[2]);
        else if (a[0] === "evwait") EVW.add(a[1]);
        else if (a[0] === "evcreate") EVC.add(a[1]);
        else if (a[0] === "lalloc") LALLOC.add(a[1]);
        else if (a[0] === "printf") PRINTF.add(a[1]);
    }
}

const LFILE = [0];
const LPATH = [""];
{
    const text = file.readFile(LIST);
    const lines = text.split("\n");
    for (let i = 0; i < lines.length; i++) {
        const line = lines[i];
        if (!line) continue;
        const tab = line.indexOf("\t");
        LFILE.push(Number(line.slice(0, tab)));
        LPATH.push(line.slice(tab + 1));
    }
}
const NLIST = LFILE.length - 1;

const L = new Map([
    ["function_definition", "FuncDef"], ["call_expression", "Call"], ["identifier", "Ident"],
    ["field_expression", "Member"], ["assignment_expression", "Assign"], ["number_literal", "NumLit"],
    ["string_literal", "StrLit"], ["char_literal", "CharLit"], ["for_statement", "For"],
    ["while_statement", "While"], ["do_statement", "Do"], ["goto_statement", "Goto"],
    ["labeled_statement", "Label"], ["if_statement", "If"], ["switch_statement", "Switch"],
    ["case_statement", "Case"], ["return_statement", "Return"], ["break_statement", "Break"],
    ["continue_statement", "Continue"], ["compound_statement", "Block"], ["expression_statement", "ExprStmt"],
    ["declaration", "VarDecl"], ["parameter_declaration", "ParamDecl"], ["field_declaration", "FieldDecl"],
    ["binary_expression", "Binary"], ["unary_expression", "Unary"], ["update_expression", "Update"],
    ["pointer_expression", "Pointer"], ["subscript_expression", "Index"], ["conditional_expression", "Ternary"],
    ["cast_expression", "Cast"], ["type_identifier", "TypeId"], ["field_identifier", "FieldId"],
    ["primitive_type", "PrimType"], ["sizeof_expression", "Sizeof"], ["sizeof_type", "SizeofT"],
    ["translation_unit", "Unit"], ["statement_identifier", "StmtId"], ["ERROR", "Error"],
]);

function lab(k) {
    let s = L.get(k);
    if (s !== undefined) return s;
    const parts = k.split("_");
    s = "";
    for (let i = 0; i < parts.length; i++) {
        const p = parts[i];
        if (p.length > 0) s += p[0].toUpperCase() + p.slice(1);
    }
    if (!/^[A-Za-z][A-Za-z0-9]*$/.test(s)) s = "Other";
    L.set(k, s);
    return s;
}

// Columnar AST node buffers (growable TypedArrays)
let nodeCap = 65536;
let NN = 0;
let aParent = new Uint32Array(nodeCap);
let aKind = new Uint16Array(nodeCap);
let aRole = new Uint8Array(nodeCap);
let aLine = new Uint32Array(nodeCap);
let aFid = new Uint32Array(nodeCap);
let aNodeId = new Uint32Array(nodeCap);
let aFlags = new Uint8Array(nodeCap);
let aNameId = new Int32Array(nodeCap);
let aOpId = new Uint16Array(nodeCap);

function growNodes() {
    const next = nodeCap * 2;
    const g = (arr, Ctor) => { const n = new Ctor(next); n.set(arr); return n; };
    aParent = g(aParent, Uint32Array);
    aKind = g(aKind, Uint16Array);
    aRole = g(aRole, Uint8Array);
    aLine = g(aLine, Uint32Array);
    aFid = g(aFid, Uint32Array);
    aNodeId = g(aNodeId, Uint32Array);
    aFlags = g(aFlags, Uint8Array);
    aNameId = g(aNameId, Int32Array);
    aOpId = g(aOpId, Uint16Array);
    nodeCap = next;
}

const kinds = [];
const kindMap = new Map();
function getKindId(k) {
    let id = kindMap.get(k);
    if (id !== undefined) return id;
    const lbl = L.get(k) ?? lab(k);
    id = kindMap.get("L:" + lbl);
    if (id === undefined) {
        id = kinds.length;
        kinds.push(lbl);
        kindMap.set("L:" + lbl, id);
    }
    kindMap.set(k, id);
    return id;
}

const roles = [""];
const roleMap = new Map([["", 0]]);
function getRoleId(r) {
    let id = roleMap.get(r);
    if (id !== undefined) return id;
    id = roles.length;
    roles.push(r);
    roleMap.set(r, id);
    return id;
}

const ops = [""];
const opMap = new Map([["", 0]]);
function getOpId(o) {
    let id = opMap.get(o);
    if (id !== undefined) return id;
    id = ops.length;
    ops.push(o);
    opMap.set(o, id);
    return id;
}

file.makeDir(ODIR, { recursive: true });
const intPath = new file.Path(ODIR + "/str.int");
if (file.exists(intPath)) file.removeAll(intPath);
const interner = new Interner({ path: intPath });

// Auxiliary AST graph edges (growable TypedArrays)
let edgeCap = 65536;
let NE = 0;
let eSrc = new Int32Array(edgeCap);
let eDst = new Int32Array(edgeCap);
let eType = new Uint8Array(edgeCap);

function addEdge(u, v, t) {
    if (NE === edgeCap) {
        const next = edgeCap * 2;
        const ns = new Int32Array(next); ns.set(eSrc); eSrc = ns;
        const nd = new Int32Array(next); nd.set(eDst); eDst = nd;
        const nt = new Uint8Array(next); nt.set(eType); eType = nt;
        edgeCap = next;
    }
    eSrc[NE] = u;
    eDst[NE] = v;
    eType[NE] = t;
    NE++;
}

// Deferred Exit-target flow edges (resolved once NN is final)
const flowExitSrc = [];
const flowExitIdx = [];
const flowExitType = [];

// Root, Exit, Body, Entry metadata
const rootU = [];
const rootFileNo = [];
const rootPathId = [];
const exitId = [];
const exitFid = [];
const bodySym = [];
const bodyAst = [];
const entryAstSym = [];
const entryAstId = [];
const entryExitSym = [];
const entryExitId = [];

// Per-chunk symbol-level columnar tables
const tblLocal = { id: [], symId: [], line: [], name: [], isConst: [], hasInit: [], ordinal: [] };
const tblParam = { id: [], symId: [], pos: [], name: [], hasName: [], type: [], isVariadic: [], isRef: [] };
const tblMemop = { id: [], symId: [], fileId: [], fn: [], dst: [], src: [], sizeArg: [], sizeBuf: [], dstTail: [], line: [] };
const tblAlloc = { id: [], symId: [], fileId: [], fn: [], sizeExpr: [], line: [] };
const tblLock = { id: [], symId: [], fileId: [], name: [], line: [] };
const tblApiUse = { id: [], symId: [], fileId: [], ns: [], fn: [], line: [] };
const tblSecret = { id: [], symId: [], fileId: [], val: [], line: [] };
const tblCfg = { id: [], fileId: [], directive: [], expr: [], line: [], isConfig: [] };

const SPECIAL = new Set([
    "call_expression", "for_statement", "while_statement", "do_statement", "case_statement",
    "binary_expression", "string_literal", "sizeof_expression", "type_qualifier",
    "storage_class_specifier", "parameter_declaration", "preproc_include", "preproc_def",
    "preproc_function_def", "preproc_if", "preproc_ifdef", "preproc_elif", "preproc_else",
    "preproc_elifdef", "struct_specifier", "union_specifier", "enum_specifier",
]);
const ISLOOP = new Set(["for_statement", "while_statement", "do_statement"]);
const OPK = new Set([
    "binary_expression", "assignment_expression", "unary_expression", "update_expression",
    "pointer_expression", "field_expression", "case_statement", "type_qualifier",
    "storage_class_specifier", "preproc_if", "preproc_ifdef", "preproc_elif", "preproc_else", "preproc_elifdef",
]);
const BINK = new Set(["binary_expression", "assignment_expression", "conditional_expression"]);
const CFGK = new Set(["preproc_if", "preproc_ifdef", "preproc_elif", "preproc_else", "preproc_elifdef"]);
const CONTK = new Set(["else_clause", "preproc_if", "preproc_ifdef", "preproc_elif", "preproc_else", "preproc_elifdef"]);
const PPK = new Set(["preproc_if", "preproc_ifdef", "preproc_elif", "preproc_elifdef", "preproc_defined", "preproc_undef", "preproc_call"]);
const TAGK = new Set(["struct_specifier", "union_specifier", "enum_specifier"]);
const DECLK = new Set(["declaration", "parameter_declaration", "function_definition", "field_declaration", "type_definition"]);
const ISSTMT = new Set([
    "declaration", "expression_statement", "if_statement", "for_statement", "while_statement",
    "do_statement", "switch_statement", "case_statement", "return_statement", "break_statement",
    "continue_statement", "goto_statement", "labeled_statement", "compound_statement",
]);
const MEMOP = new Set(["memcpy", "memmove", "strcpy", "strncpy", "strcat", "strncat", "memset", "sprintf", "snprintf"]);
const KW = new Set(["if", "while", "for", "switch", "sizeof", "return", "defined", "do"]);
const LW = new Map();
for (const w of ["lock", "trylock", "rdlock", "wrlock", "tryrdlock", "trywrlock", "timedlock", "timedrdlock", "timedwrlock", "spinlock", "acquire"]) LW.set(w, 1);
for (const w of ["unlock", "release"]) LW.set(w, 2);
for (const w of ["mutex", "mtx", "rwlock", "spin", "sem", "semaphore", "futex", "lck", "locked", "unlocked"]) LW.set(w, 3);

const ALC = new Map();
function isalloc(n) {
    let v = ALC.get(n);
    if (v !== undefined) return v;
    if (LALLOC.has(n)) { ALC.set(n, 1); return 1; }
    const lo = n.toLowerCase();
    v = ((lo.length > 5 && lo.endsWith("alloc")) || (lo.length > 4 && lo.endsWith("free")) || (lo.length > 6 && (lo.endsWith("strdup") || lo.endsWith("memdup")))) ? 1 : 0;
    ALC.set(n, v);
    return v;
}
function isev(n) {
    return n.startsWith("epoll_") || n.startsWith("io_uring_") || EVW.has(n) || EVC.has(n) || n === "kqueue" || n === "EV_SET";
}

const LSC = new Map();
function lockshape(name) {
    let r = LSC.get(name);
    if (r !== undefined) return r;
    const lo = name.toLowerCase();
    if (!/lock|acquire|release|mutex|mtx|spin|sem|futex|lck/.test(lo)) { LSC.set(name, 0); return 0; }
    const words = [];
    let start = 0;
    const n = name.length;
    for (let i = 0; i < n; i++) {
        const c = name.charCodeAt(i);
        if (c === 95) {
            if (i > start && words.length < 12) words.push(name.slice(start, i).toLowerCase());
            start = i + 1;
        } else if (c >= 65 && c <= 90 && i > 0) {
            const p = name.charCodeAt(i - 1);
            if (p >= 97 && p <= 122) {
                if (i > start && words.length < 12) words.push(name.slice(start, i).toLowerCase());
                start = i;
            }
        }
    }
    if (n > start && words.length < 12) words.push(name.slice(start).toLowerCase());
    let hard = 0, acq = 0, rel = 0, va = 0, vr = 0;
    for (let i = 0; i < words.length; i++) {
        const w = words[i];
        const lv = LW.get(w);
        if (lv === undefined) continue;
        if (lv === 1) { if (w === "acquire") va = 1; else { acq = 1; hard = 1; } }
        else if (lv === 2) { if (w === "release") vr = 1; else { rel = 1; hard = 1; } }
        else hard = 1;
    }
    const nw = words.length;
    if (!hard) r = /^(?:flock|lockf|flockfile|ftrylockfile)$/.test(name) ? 1 : (name === "funlockfile") ? 2 : 0;
    else if (rel || vr) r = 2;
    else if (nw > 1 && words[0] === "sem" && /^(?:wait|trywait|timedwait)$/.test(words[nw - 1])) r = 1;
    else if (nw > 1 && words[0] === "sem" && words[nw - 1] === "post") r = 2;
    else r = (acq || va) ? 1 : 3;
    LSC.set(name, r);
    return r;
}

function lockarg(a) {
    a = trim(a);
    while (a.length > 0 && (a[0] === "&" || a[0] === "(" || a[0] === " ")) a = a.slice(1);
    while (a.length > 0 && (a[a.length - 1] === ")" || a[a.length - 1] === " ")) {
        let lp = 0, rp = 0;
        for (let i = 0; i < a.length; i++) {
            if (a.charCodeAt(i) === 40) lp++;
            else if (a.charCodeAt(i) === 41) rp++;
        }
        if (lp < rp) a = a.slice(0, -1);
        else break;
    }
    if (firstident(a) === "") return "";
    return a.replace(/ /g, "");
}

function mcalls(s, fnlike) {
    if (!fnlike && /^[ \t]*[A-Za-z_][A-Za-z0-9_]*[ \t]*$/.test(s)) return trim(s);
    const out = [];
    const seen = new Set();
    const re = /([A-Za-z_][A-Za-z0-9_]*)[ \t]*\(/g;
    let match;
    while ((match = re.exec(s)) !== null) {
        const w = match[1];
        if (!KW.has(w) && !seen.has(w)) {
            seen.add(w);
            out.push(w);
        }
    }
    return out.join(" ");
}

// Per-file state
let FILENO = 0, CURPATH_ID = -1, D = 0, NL = 0, NCAP = 0, NLS = 0;
let FN = 0, FNDEPTH = 0, CURFID = 0, CURSTMT_U = -1, DECLD = 0, INBODY = 0, MAXROW = 0;
let FNAME = "", PSIG = "", FALLBACK = "", FDECLD = 0, NPAR = 0, FVARIADIC = 0, SLOC = 0, LASTROW = 0;
let APIROWS = 0, NLOCALS = 0, F_static = 0, F_inline = 0;
let C_cyc = 0, C_nbr = 0, C_loops = 0, C_switch = 0, C_gotos = 0, C_labels = 0, C_ret = 0;
let C_rnull = 0, C_rneg = 0, C_rzero = 0, C_errno = 0, C_calls = 0, C_fnptr = 0, C_restrict = 0;
let C_varfmt = 0, C_epoll = 0, C_uring = 0, C_kq = 0, C_lacq = 0, C_lrel = 0, C_memcpy = 0;
let CROLE = "", LEAFROLE = "";
let NSRC = 0, NEND = 0, DESYNC = 0;

// Stacks indexed by depth D (1-based; 0 is root sentinel)
const K = [""], EP = [0], ROLE = [""], EL = [0], ID = [0], U = [0];
const ROWV = [0], ERV = [0], NAME = [""], OP = [""];
const PDECL = [0], TT = [""], PNAMED = [0], PABS = [0], PSTMT_U = [-1], STN = [0], SMARK = [0];
const HASIN = [0], SZT = [0], HASBODY = [0], CALLEE = [""], CALLFP = [0], ARGN = [0], ARGT = [null];
const CFGX = [""], INC = [""], INCREL = [0], MNAME = [""], MBODY = [""], TAGNAME = [""];

// Loop stack
const LS = [0];

// Capture stack (1-based)
const CAPD = [0], CAPA = [0], CAPN = [0], CAPT = [null];

// Scope tracking (maps name -> local AST node index u)
const LN = [""], LPREV = [-1];
const CUR = new Map();
const GDECL = new Map();

// CFG statement table (1-based)
let NST = 0, SBODY = 0, EXITID = 0, EXITIDX = 0, NGT = 0;
const SK = [""], SID = [0], SU = [0], SROLE = [""], SC = [null], SCOND = [0], SNAME = [""], SOP = [""];
const LBL = new Map();
const GT = [0];

function declare(name, u) {
    NL++;
    LN[NL] = name;
    const prev = CUR.get(name);
    LPREV[NL] = prev === undefined ? -1 : prev;
    CUR.set(name, u);
}
function unwind(mark) {
    while (NL > mark) {
        if (LPREV[NL] === -1) CUR.delete(LN[NL]);
        else CUR.set(LN[NL], LPREV[NL]);
        NL--;
    }
}
function sloc(row) {
    if (INBODY && row > LASTROW) {
        SLOC++;
        LASTROW = row;
    }
}

function text(s, istok) {
    for (let j = 1; j <= NCAP; j++) {
        if (istok && CAPA[j] && D === CAPD[j]) {
            if (s === "(" || s === ")") continue;
            if (s === ",") {
                CAPN[j]++;
                CAPT[j][CAPN[j]] = "";
                continue;
            }
        }
        const cur = CAPT[j][CAPN[j]];
        if (cur.length >= 200) continue;
        let piece;
        if (istok && s === ",") piece = ", ";
        else if (istok && BINK.has(K[D]) && s !== "(" && s !== ")") piece = " " + s + " ";
        else if (cur.length > 0 && s.length > 0) {
            const c1 = cur.charCodeAt(cur.length - 1);
            const c2 = s.charCodeAt(0);
            piece = (c1 < 128 && IS_ID[c1] && c2 < 128 && IS_ID[c2]) ? " " + s : s;
        } else piece = s;
        CAPT[j][CAPN[j]] = cur + piece;
    }
    if (DECLD > 0 && s.length > 0) {
        const c0 = s.charCodeAt(0);
        if (c0 < 128 && IS_ID0[c0] && TT[DECLD].length < 160) {
            const r = (D === DECLD) ? (istok ? "" : LEAFROLE) : ROLE[DECLD + 1];
            if (r !== "declarator" && r !== "body" && r !== "value" && r !== "default_value") {
                TT[DECLD] = TT[DECLD] === "" ? s : TT[DECLD] + " " + s;
            }
        }
    }
}

function attach(ep, u) {
    if (ep <= 0) {
        rootU.push(u);
        rootFileNo.push(FILENO);
        rootPathId.push(CURPATH_ID);
        return;
    }
    if (ISLOOP.has(K[ep])) {
        if (CROLE === "body") addEdge(U[ep], u, EDGE_LBODY);
        else if (CROLE === "condition") {
            addEdge(U[ep], u, EDGE_LCOND);
            if (STN[ep]) SCOND[STN[ep]] = 1;
        }
    } else if (K[ep] === "argument_list" && K[EP[ep]] === "call_expression") {
        addEdge(U[EP[ep]], u, EDGE_ARG);
        CROLE = "arg";
    }
}

function hasWord(t, w) {
    return t === w || t.startsWith(w + " ") || t.endsWith(" " + w) || t.includes(" " + w + " ");
}

function declname(name, u, row) {
    let lv = D, ptr = 0, arr = 0, init = 0;
    const isfn = (K[D] === "function_declarator");
    while (lv > 0) {
        const k = K[lv];
        if (k === "pointer_declarator") ptr++;
        else if (k === "array_declarator") arr++;
        else if (k === "init_declarator") init = 1;
        else if (k !== "function_declarator" && k !== "parenthesized_declarator" && k !== "attributed_declarator") break;
        lv--;
    }
    const k = K[lv];
    if (k === "function_definition") {
        if (isfn && lv === FNDEPTH && FNAME === "") {
            FNAME = name;
            FDECLD = D;
            for (; ptr > 0; ptr--) TT[lv] += " *";
        }
    } else if (k === "declaration") {
        const t = TT[lv];
        if (isfn) {
            if (!FN) fact("P\t" + FILENO + "\t" + name + "\t" + (row + 1) + "\t" + (hasWord(t, "static") ? 1 : 0));
        } else if (FN) {
            NLOCALS++;
            const lid = nid();
            tblLocal.id.push(lid);
            tblLocal.symId.push(CURFID);
            tblLocal.line.push(row + 1);
            tblLocal.name.push(name);
            tblLocal.isConst.push(hasWord(t, "const") ? 1 : 0);
            tblLocal.hasInit.push(init);
            tblLocal.ordinal.push(NLOCALS - 1);
            declare(name, u);
        } else if (lv <= 1 || (K[lv - 1] !== "function_definition" && K[lv - 1] !== "compound_statement")) {
            fact(
                "G\t" + FILENO + "\t" + name + "\t" + (row + 1) + "\t" +
                (hasWord(t, "static") ? 1 : 0) + "\t" + (hasWord(t, "extern") ? 1 : 0) + "\t" +
                (hasWord(t, "const") ? 1 : 0) + "\t" + (hasWord(t, "volatile") ? 1 : 0) + "\t" +
                (hasWord(t, "_Atomic") ? 1 : 0) + "\t" + ptr + "\t" + arr + "\t" + init
            );
            GDECL.set(name, u);
        }
    } else if (k === "parameter_declaration") {
        if (FN && !INBODY && FDECLD > 0 && lv === FDECLD + 2) {
            for (let p = ptr; p > 0; p--) TT[lv] += " *";
            PNAMED[lv] = 1;
            const pid = nid();
            tblParam.id.push(pid);
            tblParam.symId.push(CURFID);
            tblParam.pos.push(NPAR++);
            tblParam.name.push(name);
            tblParam.hasName.push(1);
            tblParam.type.push(clean(TT[lv]));
            tblParam.isVariadic.push(0);
            tblParam.isRef.push((ptr + arr) > 0 ? 1 : 0);
            declare(name, u);
        }
    } else if (k === "type_definition") {
        fact("T\t" + FILENO + "\ttypedef\t" + name + "\t" + (row + 1));
    }
}

function use(name, u, ep, row) {
    if (name === "errno" && FN) C_errno++;
    const amp = (K[ep] === "pointer_expression" && OP[ep] === "&") ? 1 : 0;
    let w = 0, lv = ep, r = CROLE;
    while (lv > 0 && (K[lv] === "field_expression" || K[lv] === "subscript_expression") && r === "argument") {
        r = ROLE[lv];
        lv = EP[lv];
    }
    if (lv > 0 && ((K[lv] === "assignment_expression" && r === "left") || K[lv] === "update_expression")) w = 1;
    const rwType = amp ? EDGE_REFERS_A : (w && lv === ep) ? EDGE_REFERS_W : EDGE_REFERS_R;
    const curU = CUR.get(name);
    if (curU !== undefined) {
        addEdge(u, curU, rwType);
        return;
    }
    const gU = GDECL.get(name);
    if (gU !== undefined) {
        addEdge(u, gU, rwType);
    }
    if (w && FN) fact("W\t" + CURFID + "\t" + name);
    if (!PPK.has(K[ep])) fact("A\t" + FILENO + "\t" + CURFID + "\t" + name + "\t" + (row + 1) + "\t" + amp);
}

function heur(name, d, line) {
    const n = ARGN[d] || 0;
    const args = ARGT[d];
    let at = "";
    for (let i = 1; i <= n; i++) at += (i > 1 ? ", " : "") + args[i];
    at = clean(at);
    if (MEMOP.has(name)) {
        let dst = "", src = "", sz = "";
        if (name === "memset") {
            dst = n >= 1 ? args[1] : "";
            if (n > 2) sz = args[3];
        } else if (name === "snprintf" || name === "sprintf") {
            dst = n >= 1 ? args[1] : "";
            if (n > 1) sz = args[2];
            if (n > 2) src = args[3];
        } else {
            dst = n >= 1 ? args[1] : "";
            if (n > 1) src = args[2];
            if (n > 2) sz = args[3];
        }
        if (n < 1) dst = "";
        let sb = "";
        let op = trim(sz);
        if (op.startsWith("sizeof")) {
            op = trim(op.slice(6));
            if (op.startsWith("(")) {
                op = op.slice(1).replace(/\)$/, "");
                op = trim(op);
                if (/(?:struct|union|enum) /.test(op)) op = "";
            }
            sb = firstident(op);
        } else if (op !== "" && !/^[-0-9]/.test(op)) {
            sb = firstident(op);
        }
        let dt = pathtail(dst);
        if (dt === "") dt = dst;
        const mid = nid();
        tblMemop.id.push(mid);
        tblMemop.symId.push(CURFID);
        tblMemop.fileId.push(FILENO);
        tblMemop.fn.push(name);
        tblMemop.dst.push(clean(dst.slice(0, 120)));
        tblMemop.src.push(clean(src.slice(0, 120)));
        tblMemop.sizeArg.push(clean(sz.slice(0, 120)));
        tblMemop.sizeBuf.push(clean(sb.slice(0, 80)));
        tblMemop.dstTail.push(clean(dt.slice(0, 80)));
        tblMemop.line.push(line);
        C_memcpy++;
    }
    if (isalloc(name) && !isfree(name)) {
        const aid = nid();
        tblAlloc.id.push(aid);
        tblAlloc.symId.push(CURFID);
        tblAlloc.fileId.push(FILENO);
        tblAlloc.fn.push(name);
        tblAlloc.sizeExpr.push(squeeze(at).slice(0, 150));
        tblAlloc.line.push(line);
    }
    let ls = lockshape(name);
    if (ls === 1 || ls === 2) {
        if ((name === "flock" || name === "lockf") && (at.includes("LOCK_UN") || at.includes("F_ULOCK"))) ls = 2;
        if (ls === 1) C_lacq++; else C_lrel++;
        if (n > 0) {
            const nm = lockarg(args[1]);
            if (nm !== "") {
                const lkid = nid();
                tblLock.id.push(lkid);
                tblLock.symId.push(CURFID);
                tblLock.fileId.push(FILENO);
                tblLock.name.push(clean(nm.slice(0, 80)));
                tblLock.line.push(line);
            }
        }
    }
    if (isev(name)) {
        if (name.startsWith("epoll_")) C_epoll++;
        else if (name.startsWith("io_uring_")) C_uring++;
        else C_kq++;
    }
    const ns = NSF.get(name);
    if (ns !== undefined && APIROWS < 12) {
        const apid = nid();
        tblApiUse.id.push(apid);
        tblApiUse.symId.push(CURFID);
        tblApiUse.fileId.push(FILENO);
        tblApiUse.ns.push(ns);
        tblApiUse.fn.push(name);
        tblApiUse.line.push(line);
        APIROWS++;
    }
    if (FVARIADIC && PRINTF.has(name)) C_varfmt++;
}

function reg(d, kind, role, par) {
    const n = ++NST;
    SK[n] = kind;
    SID[n] = ID[d];
    SU[n] = U[d];
    SROLE[n] = role;
    SC[n] = [];
    SCOND[n] = 0;
    SNAME[n] = "";
    SOP[n] = "";
    if (par) SC[par].push(n);
    STN[d] = n;
}
function sok(pk, role) {
    if (ISLOOP.has(pk)) return role === "body";
    if (pk === "if_statement") return role === "consequence" || role === "alternative";
    return true;
}
function flow(a, b, when) {
    if (b === "" || b === 0) return;
    if (b === "X") {
        flowExitSrc.push(SU[a]);
        flowExitIdx.push(EXITIDX);
        flowExitType.push(FLOW_WHEN_TO_EXIT[when]);
    } else {
        addEdge(SU[a], SU[b], FLOW_WHEN_TO_AST[when]);
    }
}
function chain(n, nxt, brk, cnt) {
    let e = nxt;
    const kids = SC[n];
    for (let i = kids.length - 1; i >= 0; i--) e = cfg(kids[i], e, brk, cnt);
    return e;
}
function cfg(n, nxt, brk, cnt) {
    const k = SK[n];
    if (k === "compound_statement" || CONTK.has(k)) return chain(n, nxt, brk, cnt);
    if (k === "if_statement") {
        let t = nxt, f = nxt;
        const kids = SC[n];
        for (let i = 0; i < kids.length; i++) {
            const c = kids[i];
            if (SROLE[c] === "alternative") f = cfg(c, nxt, brk, cnt);
            else t = cfg(c, nxt, brk, cnt);
        }
        flow(n, t, "true");
        flow(n, f, "false");
        return n;
    }
    if (k === "while_statement" || k === "for_statement") {
        let b = n;
        const kids = SC[n];
        for (let i = 0; i < kids.length; i++) b = cfg(kids[i], n, nxt, n);
        flow(n, b, "true");
        if (k === "while_statement" || SCOND[n]) flow(n, nxt, "false");
        return n;
    }
    if (k === "do_statement") {
        let b = n;
        const kids = SC[n];
        for (let i = 0; i < kids.length; i++) b = cfg(kids[i], n, nxt, n);
        flow(n, b, "true");
        flow(n, nxt, "false");
        return b;
    }
    if (k === "switch_statement") {
        let hasdef = 0;
        const kids = SC[n];
        if (kids.length > 0) {
            const body = kids[0];
            const bkids = SC[body];
            let e = nxt;
            for (let i = bkids.length - 1; i >= 0; i--) {
                const c = bkids[i];
                e = cfg(c, e, nxt, cnt);
                if (SK[c] === "case_statement") {
                    flow(n, c, "case");
                    if (SOP[c] === "default") hasdef = 1;
                }
            }
        }
        if (!hasdef) flow(n, nxt, "default");
        return n;
    }
    if (k === "case_statement") {
        const e = chain(n, nxt, brk, cnt);
        flow(n, e, "");
        return n;
    }
    if (k === "labeled_statement") {
        LBL.set(SNAME[n], n);
        const e = chain(n, nxt, brk, cnt);
        flow(n, e, "");
        return n;
    }
    if (k === "return_statement") { flow(n, "X", ""); return n; }
    if (k === "break_statement") { flow(n, brk, ""); return n; }
    if (k === "continue_statement") { flow(n, cnt, ""); return n; }
    if (k === "goto_statement") { GT[++NGT] = n; return n; }
    flow(n, nxt, "");
    return n;
}
function buildcfg() {
    EXITID = nid();
    EXITIDX = exitId.length;
    exitId.push(EXITID);
    exitFid.push(CURFID);
    NGT = 0;
    LBL.clear();
    const e = cfg(SBODY, "X", "", "");
    if (e !== "X" && e !== "") {
        entryAstSym.push(CURFID);
        entryAstId.push(SID[e]);
    } else {
        entryExitSym.push(CURFID);
        entryExitId.push(EXITID);
    }
    for (let i = 1; i <= NGT; i++) {
        const target = LBL.get(SNAME[GT[i]]);
        if (target !== undefined) flow(GT[i], target, "");
    }
}

function opennode(kind, role, srow, scol, erow) {
    D++;
    K[D] = kind;
    let ep = D - 1;
    while (ep > 0 && EL[ep]) ep--;
    EP[D] = ep;
    if (role === "" && D > 1 && EL[D - 1]) role = ROLE[D - 1];
    ROLE[D] = role;
    if (kind === "parenthesized_expression") {
        EL[D] = 1;
        ID[D] = ID[ep];
        U[D] = U[ep];
        return;
    }
    EL[D] = 0;
    const u = NN++;
    if (u === nodeCap) growNodes();
    const id = ++NID + BASE;
    ID[D] = id;
    U[D] = u;
    aParent[u] = ep > 0 ? U[ep] : 0xFFFFFFFF;
    aKind[u] = getKindId(kind);
    aLine[u] = srow + 1;
    aNodeId[u] = id;
    aFlags[u] = 0;
    aNameId[u] = -1;
    aOpId[u] = 0;

    ROWV[D] = srow;
    ERV[D] = erow;
    NAME[D] = "";
    OP[D] = "";
    if (SPECIAL.has(kind)) {
        CALLEE[D] = "";
        CALLFP[D] = 0;
        ARGN[D] = 0;
        SZT[D] = 0;
        HASBODY[D] = 0;
        CFGX[D] = "";
        INC[D] = "";
        INCREL[D] = 0;
        MNAME[D] = "";
        MBODY[D] = "";
        TAGNAME[D] = "";
    }

    CROLE = role;
    attach(ep, u);
    ROLE[D] = role = CROLE;
    aRole[u] = getRoleId(role);
    if (INBODY && srow > LASTROW) { SLOC++; LASTROW = srow; }

    if (kind === "function_definition" && !FN) {
        FN = 1; FNDEPTH = D; CURFID = nid(); FNAME = ""; PSIG = ""; FALLBACK = "";
        FDECLD = 0; NPAR = 0; FVARIADIC = 0; SLOC = 0; INBODY = 0; APIROWS = 0; NLOCALS = 0;
        F_static = 0; F_inline = 0;
        C_cyc = C_nbr = C_loops = C_switch = C_gotos = C_labels = C_ret = C_rnull = C_rneg = C_rzero = 0;
        C_errno = C_calls = C_fnptr = C_restrict = C_varfmt = C_epoll = C_uring = C_kq = C_lacq = C_lrel = C_memcpy = 0;
        NST = 0; SBODY = 0;
        SMARK[D] = NL;
    }
    aFid[u] = CURFID;
    if (DECLK.has(kind)) {
        PDECL[D] = DECLD; DECLD = D; TT[D] = ""; PNAMED[D] = 0; PABS[D] = 0;
    } else if (DECLD > 0 && D === DECLD + 1 && kind.startsWith("abstract_")) {
        PABS[DECLD] = 1;
    }
    if (ISSTMT.has(kind)) {
        PSTMT_U[D] = CURSTMT_U;
        CURSTMT_U = u;
        aFlags[u] |= FLAG_STMT;
    }
    STN[D] = 0;
    if (FN && (ISSTMT.has(kind) || CONTK.has(kind))) {
        if (D === FNDEPTH + 1 && role === "body") {
            reg(D, kind, role, 0);
            SBODY = STN[D];
        } else if (STN[ep] && sok(K[ep], role)) {
            reg(D, kind, role, STN[ep]);
        }
    }
    if (kind === "compound_statement" || kind === "for_statement") {
        SMARK[D] = NL;
        if (FN && D === FNDEPTH + 1 && role === "body") {
            INBODY = 1;
            LASTROW = srow - 1;
            sloc(srow);
        }
    }
    if (ISLOOP.has(kind)) {
        if (FN) { C_loops++; C_cyc++; }
        if (NLS > 0) HASIN[LS[NLS]] = 1;
        LS[++NLS] = D;
        HASIN[D] = 0;
    } else if (FN) {
        if (kind === "if_statement") { C_cyc++; C_nbr++; }
        else if (kind === "switch_statement") C_switch++;
        else if (kind === "goto_statement") C_gotos++;
        else if (kind === "labeled_statement") C_labels++;
        else if (kind === "return_statement") C_ret++;
        else if (kind === "null" && K[ep] === "return_statement") C_rnull++;
        else if (kind === "conditional_expression") C_cyc++;
        else if (kind === "variadic_parameter" && !INBODY && FDECLD > 0 && D === FDECLD + 2) {
            FVARIADIC = 1;
            const pid = nid();
            tblParam.id.push(pid);
            tblParam.symId.push(CURFID);
            tblParam.pos.push(NPAR);
            tblParam.name.push("");
            tblParam.hasName.push(0);
            tblParam.type.push("...");
            tblParam.isVariadic.push(1);
            tblParam.isRef.push(0);
        }
    }
    if (kind === "argument_list" && K[ep] === "call_expression") {
        NCAP++; CAPD[NCAP] = D; CAPA[NCAP] = 1; CAPN[NCAP] = 1; CAPT[NCAP] = ["", ""];
    } else if (role === "condition" && (K[ep] === "preproc_if" || K[ep] === "preproc_elif")) {
        NCAP++; CAPD[NCAP] = D; CAPA[NCAP] = 0; CAPN[NCAP] = 1; CAPT[NCAP] = ["", ""];
    } else if (role === "type" && K[ep] === "sizeof_expression") {
        SZT[ep] = 1;
    } else if (role === "body" && TAGK.has(K[ep])) {
        HASBODY[ep] = 1;
    }
}

function closenode(kind) {
    if (K[D] !== kind) { DESYNC++; if (D > 0) D--; return; }
    if (EL[D]) { D--; return; }
    const ep = EP[D];
    const u = U[D];
    if (INBODY && ERV[D] > LASTROW) { SLOC++; LASTROW = ERV[D]; }
    if (NCAP > 0 && CAPD[NCAP] === D) {
        if (CAPA[NCAP]) {
            let n = CAPN[NCAP];
            if (n === 1 && CAPT[NCAP][1] === "") n = 0;
            ARGN[ep] = n;
            ARGT[ep] = CAPT[NCAP];
        } else {
            CFGX[ep] = CAPT[NCAP][1];
        }
        NCAP--;
    }
    if (SPECIAL.has(kind)) {
        if (kind === "call_expression") {
            const name = CALLEE[D];
            const line = ROWV[D] + 1;
            NAME[D] = name;
            if (FN) {
                C_calls++;
                if (name === "" || CALLFP[D]) C_fnptr++;
            }
            if (CURSTMT_U >= 0) addEdge(CURSTMT_U, u, EDGE_DOES);
            if (name !== "" && !CALLFP[D]) {
                fact("C\t" + FILENO + "\t" + CURFID + "\t" + name + "\t" + line + "\t" + ID[D] + "\t" + (K[ep] === "expression_statement" ? 1 : 0));
                if (FN) heur(name, D, line);
            }
            CALLEE[D] = ""; CALLFP[D] = 0; ARGN[D] = 0;
        } else if (ISLOOP.has(kind)) {
            aFlags[u] |= FLAG_LOOP | (HASIN[D] ? 0 : FLAG_INNER);
            NLS--;
        } else if (kind === "case_statement") {
            if (FN && OP[D] === "case") { C_cyc++; C_nbr++; }
        } else if (kind === "binary_expression") {
            if (FN && (OP[D] === "&&" || OP[D] === "||")) C_cyc++;
        } else if (kind === "string_literal") {
            const v = NAME[D];
            if (ROLE[D] === "path" && K[ep] === "preproc_include") {
                INC[ep] = v; INCREL[ep] = 1;
            } else if (FN && v.length >= 12 && !v.includes(" ")) {
                const lo = v.toLowerCase();
                if (/passw|secret|api_key|apikey|token|credential|private_key|auth_key|access_key/.test(lo)) {
                    const sid = nid();
                    tblSecret.id.push(sid);
                    tblSecret.symId.push(CURFID);
                    tblSecret.fileId.push(FILENO);
                    tblSecret.val.push(clean(v.slice(0, 200)));
                    tblSecret.line.push(ROWV[D] + 1);
                }
            }
        } else if (kind === "sizeof_expression") {
            if (SZT[D]) {
                K[D] = "sizeof_type";
                aKind[u] = getKindId("sizeof_type");
                SZT[D] = 0;
            }
        } else if (kind === "type_qualifier") {
            if (FN && !INBODY && (OP[D] === "restrict" || OP[D] === "__restrict" || OP[D] === "__restrict__")) C_restrict++;
            NAME[D] = OP[D]; OP[D] = "";
        } else if (kind === "storage_class_specifier") {
            if (FN && D === FNDEPTH + 1) {
                if (OP[D] === "static") F_static = 1;
                else if (OP[D].includes("inline")) F_inline = 1;
            }
            NAME[D] = OP[D]; OP[D] = "";
        } else if (kind === "parameter_declaration") {
            if (FN && !INBODY && FDECLD > 0 && D === FDECLD + 2 && !PNAMED[D] && PABS[D]) TT[D] += " *";
            if (FN && !INBODY && FDECLD > 0 && D === FDECLD + 2) PSIG = PSIG === "" ? TT[D] : PSIG + ", " + TT[D];
            if (FN && !INBODY && FDECLD > 0 && D === FDECLD + 2 && !PNAMED[D] && TT[D] !== "void") {
                const pid = nid();
                tblParam.id.push(pid);
                tblParam.symId.push(CURFID);
                tblParam.pos.push(NPAR++);
                tblParam.name.push("");
                tblParam.hasName.push(0);
                tblParam.type.push(clean(TT[D]));
                tblParam.isVariadic.push(0);
                tblParam.isRef.push(0);
            }
        } else if (kind === "preproc_include") {
            if (INC[D] !== "") fact("I\t" + FILENO + "\t" + clean(INC[D]) + "\t" + (INCREL[D] ? 1 : 0) + "\t" + (ROWV[D] + 1));
            INC[D] = ""; INCREL[D] = 0;
        } else if (kind === "preproc_def" || kind === "preproc_function_def") {
            const isFnDef = kind === "preproc_function_def" ? 1 : 0;
            if (MNAME[D] !== "") fact("M\t" + FILENO + "\t" + MNAME[D] + "\t" + (ROWV[D] + 1) + "\t" + isFnDef + "\t" + mcalls(MBODY[D], isFnDef));
            NAME[D] = MNAME[D]; MNAME[D] = ""; MBODY[D] = "";
        } else if (CFGK.has(kind)) {
            const v = OP[D].replace(/^#[ \t]*/, "");
            const x = clean(trim(CFGX[D]).slice(0, 160));
            const cid = nid();
            tblCfg.id.push(cid);
            tblCfg.fileId.push(FILENO);
            tblCfg.directive.push(v);
            tblCfg.expr.push(x);
            tblCfg.line.push(ROWV[D] + 1);
            tblCfg.isConfig.push(/CONFIG_|HAVE_|USE_/.test(x) ? 1 : 0);
            CFGX[D] = ""; NAME[D] = x; OP[D] = v;
        } else if (TAGK.has(kind)) {
            if (HASBODY[D] && TAGNAME[D] !== "") {
                const v = kind.replace(/_specifier$/, "");
                fact("T\t" + FILENO + "\t" + v + "\t" + TAGNAME[D] + "\t" + (ROWV[D] + 1));
            }
            NAME[D] = TAGNAME[D]; HASBODY[D] = 0; TAGNAME[D] = "";
        }
    }
    if (STN[D]) {
        if (kind === "goto_statement" || kind === "labeled_statement") SNAME[STN[D]] = NAME[D];
        else if (kind === "case_statement") SOP[STN[D]] = OP[D];
    }
    if (kind === "compound_statement" || kind === "for_statement") unwind(SMARK[D]);
    if (ISSTMT.has(kind)) CURSTMT_U = PSTMT_U[D];
    if (DECLK.has(kind)) DECLD = PDECL[D];
    if (FN && D === FNDEPTH) {
        if (FNAME === "") FNAME = FALLBACK !== "" ? FALLBACK : "(anon)";
        NAME[D] = FNAME;
        if (FNAME !== "") {
            fact(
                "S\t" + CURFID + "\t" + FNAME + "\t" + FILENO + "\t" + (ROWV[D] + 1) + "\t" + (ERV[D] + 1) + "\t" +
                SLOC + "\t" + F_static + "\t" + F_inline + "\t" + FVARIADIC + "\t" + NPAR + "\t" + (C_cyc + 1) + "\t" +
                C_nbr + "\t" + C_loops + "\t" + C_switch + "\t" + C_gotos + "\t" + C_labels + "\t" + C_ret + "\t" +
                C_rnull + "\t" + C_rneg + "\t" + C_rzero + "\t" + C_errno + "\t" + C_calls + "\t" + C_fnptr + "\t" +
                C_restrict + "\t" + C_varfmt + "\t" + C_epoll + "\t" + C_uring + "\t" + C_kq + "\t" + C_lacq + "\t" +
                C_lrel + "\t" + C_memcpy + "\t" + NLOCALS + "\t" + clean(TT[D]) + "\t" + clean(TT[D] + " " + FNAME + "(" + PSIG + ")")
            );
            bodySym.push(CURFID);
            bodyAst.push(ID[D]);
            if (SBODY) buildcfg();
        }
        unwind(SMARK[D]);
        FN = 0; INBODY = 0; FDECLD = 0; F_static = 0; F_inline = 0;
        if (NAME[D] !== "") aNameId[u] = interner.intern(cleanName(NAME[D], false));
        if (OP[D] !== "") aOpId[u] = getOpId(OP[D]);
        CURFID = 0;
        D--;
        return;
    }
    if (NAME[D] !== "") aNameId[u] = interner.intern(cleanName(NAME[D], false));
    if (OP[D] !== "") aOpId[u] = getOpId(OP[D]);
    D--;
}

function leaf(kind, role, srow, scol, erow, txt) {
    let ep = D;
    while (ep > 0 && EL[ep]) ep--;
    if (role === "" && D > 0 && EL[D]) role = ROLE[D];
    const u = NN++;
    if (u === nodeCap) growNodes();
    const id = ++NID + BASE;
    aParent[u] = ep > 0 ? U[ep] : 0xFFFFFFFF;
    aKind[u] = getKindId(kind);
    aLine[u] = srow + 1;
    aFid[u] = CURFID;
    aNodeId[u] = id;
    aFlags[u] = 0;
    aOpId[u] = 0;

    CROLE = role;
    attach(ep, u);
    role = CROLE;
    aRole[u] = getRoleId(role);

    if (INBODY) {
        if (srow > LASTROW) { SLOC++; LASTROW = srow; }
        if (erow > LASTROW && erow > srow) { SLOC++; LASTROW = erow; }
    }
    const pk = K[ep];
    let name = "";
    let safeName = false;
    if (kind === "identifier") {
        if (FN && !INBODY && FALLBACK === "") FALLBACK = txt;
        name = txt;
        safeName = true;
        if (role === "declarator") declname(txt, u, srow);
        else if (role === "function" && pk === "call_expression") {
            CALLEE[ep] = txt;
            const curU = CUR.get(txt);
            if (curU !== undefined) {
                CALLFP[ep] = 1;
                addEdge(u, curU, EDGE_REFERS_R);
            }
        } else if (role === "name" && (pk === "preproc_def" || pk === "preproc_function_def")) MNAME[ep] = txt;
        else if (role === "name" && pk === "preproc_ifdef") CFGX[ep] = txt;
        else if (pk === "parameter_list" && FN && !INBODY && FDECLD > 0 && ep === FDECLD + 1) {
            const pid = nid();
            tblParam.id.push(pid);
            tblParam.symId.push(CURFID);
            tblParam.pos.push(NPAR++);
            tblParam.name.push(txt);
            tblParam.hasName.push(1);
            tblParam.type.push("");
            tblParam.isVariadic.push(0);
            tblParam.isRef.push(0);
            declare(txt, u);
        } else if (pk !== "enumerator" && pk !== "preproc_params") {
            if (pk === "return_statement" && (txt === "NULL" || txt === "nullptr")) C_rnull++;
            if (role === "condition" && (pk === "preproc_if" || pk === "preproc_elif")) CFGX[ep] = txt;
            if (role === "path" && pk === "preproc_include") { INC[ep] = txt; INCREL[ep] = 0; }
            use(txt, u, ep, srow);
        }
    } else if (kind === "number_literal") {
        name = txt;
        safeName = true;
        if (FN) {
            if (pk === "return_statement") {
                if (txt === "0") C_rzero++;
                else if (/^-[0-9]+$/.test(txt)) C_rneg++;
            } else if (pk === "unary_expression" && OP[ep] === "-" && K[EP[ep]] === "return_statement" && /^[0-9]+$/.test(txt)) {
                C_rneg++;
            }
        }
        if (role === "condition" && (pk === "preproc_if" || pk === "preproc_elif")) CFGX[ep] = txt;
    } else if (kind === "string_content" || kind === "escape_sequence" || kind === "character") {
        if (NAME[ep].length < 4096) NAME[ep] = (NAME[ep] + txt).slice(0, 4096);
        name = txt;
    } else if (kind === "field_identifier") {
        name = txt;
        safeName = true;
        if (pk === "field_expression") NAME[ep] = txt;
    } else if (kind === "statement_identifier") {
        name = txt;
        safeName = true;
        if (pk === "goto_statement" || pk === "labeled_statement") NAME[ep] = txt;
    } else if (kind === "type_identifier") {
        name = txt;
        safeName = true;
        if (role === "name" && TAGK.has(pk)) TAGNAME[ep] = txt;
        else if (role === "declarator") declname(txt, u, srow);
    } else if (kind === "primitive_type") {
        name = txt;
        safeName = true;
    } else if (kind === "null") {
        name = txt;
        safeName = true;
        if (pk === "return_statement" && FN) C_rnull++;
    } else if (kind === "system_lib_string") {
        name = txt;
        if (pk === "preproc_include") { INC[ep] = txt.slice(1, -1); INCREL[ep] = 0; }
    } else if (kind === "preproc_arg") {
        if (pk === "preproc_def" || pk === "preproc_function_def") MBODY[ep] = txt;
        name = txt.slice(0, 200);
    } else if (kind === "preproc_directive") {
        name = txt;
    }
    LEAFROLE = role;
    if (NCAP || (DECLD > 0 && (D === DECLD || ROLE[DECLD + 1] !== "body"))) text(txt, 0);
    aNameId[u] = name === "" ? -1 : interner.intern(cleanName(name, safeName));
}

function startfile() {
    NSRC++;
    if (NSRC > NLIST) { DESYNC++; return; }
    FILENO = LFILE[NSRC];
    CURPATH_ID = interner.intern(LPATH[NSRC]);
    D = 0; NL = 0; NCAP = 0; NLS = 0;
    FN = 0; CURFID = 0; CURSTMT_U = -1; DECLD = 0; INBODY = 0; MAXROW = 0;
    GDECL.clear();
    CUR.clear();
}
function endfile() {
    if (D !== 0) DESYNC++;
    NEND++;
    fact("F\t" + FILENO + "\t" + MAXROW);
}

let cparseFailed = 0;
if (INPROC) {
    const { parseFileEvents } = await import("../cparse.js");
    const pathList = file.readFile(PATHS).split("\n").filter(Boolean);
    const res = parseFileEvents(pathList, { preFile: PREFILE, incDir: INCDIR }, (tag, a, b, c, d) => {
        if (tag === "T") {
            if (D > 0 && !EL[D] && OPK.has(K[D]) && OP[D] === "") OP[D] = a;
            if (NCAP || (DECLD > 0 && (D === DECLD || ROLE[DECLD + 1] !== "body"))) text(a, 1);
        } else if (tag === "V") {
            const r = c - 1;
            if (r > MAXROW) MAXROW = r;
            leaf(a, b, r, 0, r, d === undefined ? "" : d);
        } else if (tag === "O") {
            const r = c - 1;
            if (r > MAXROW) MAXROW = r;
            opennode(a, b, r, 0, r);
        } else if (tag === "C") {
            if (D > 0) {
                const r = a - 1;
                if (r > MAXROW) MAXROW = r;
                if (!EL[D]) ERV[D] = r;
                closenode(K[D]);
            } else {
                DESYNC++;
            }
        } else if (tag === "S") {
            startfile();
        } else if (tag === "E") {
            if (a > MAXROW) MAXROW = a;
            endfile();
        } else {
            DESYNC++;
        }
    });
    if (res.errors.length > 0) {
        const w = sys.stderr().getWriter();
        await w.write(res.errors.join(""));
        await w.close();
    }
    cparseFailed = res.failed;
} else {
    for await (const batch of file.lines(sys.stdin(), { batch: true })) {
        for (let bi = 0; bi < batch.length; bi++) {
            const line = batch[bi];
            if (line.length === 0) { DESYNC++; continue; }
            const c0 = line.charCodeAt(0);
            if (c0 === 84 && line.charCodeAt(1) === 9) { // T\t
                const t = line.slice(2);
                if (D > 0 && !EL[D] && OPK.has(K[D]) && OP[D] === "") OP[D] = t;
                if (NCAP || (DECLD > 0 && (D === DECLD || ROLE[DECLD + 1] !== "body"))) text(t, 1);
            } else if (c0 === 86 && line.charCodeAt(1) === 9) { // V\t
                const t1 = line.indexOf("\t", 2);
                const t2 = line.indexOf("\t", t1 + 1);
                const t3 = line.indexOf("\t", t2 + 1);
                const kind = line.slice(2, t1);
                const role = line.slice(t1 + 1, t2);
                const r = Number(t3 >= 0 ? line.slice(t2 + 1, t3) : line.slice(t2 + 1)) - 1;
                const txt = t3 >= 0 ? line.slice(t3 + 1) : "";
                if (r > MAXROW) MAXROW = r;
                leaf(kind, role, r, 0, r, txt);
            } else if (c0 === 79 && line.charCodeAt(1) === 9) { // O\t
                const t1 = line.indexOf("\t", 2);
                const t2 = line.indexOf("\t", t1 + 1);
                const kind = line.slice(2, t1);
                const role = line.slice(t1 + 1, t2);
                const r = Number(line.slice(t2 + 1)) - 1;
                if (r > MAXROW) MAXROW = r;
                opennode(kind, role, r, 0, r);
            } else if (c0 === 67 && line.charCodeAt(1) === 9) { // C\t
                if (D > 0) {
                    const r = Number(line.slice(2)) - 1;
                    if (r > MAXROW) MAXROW = r;
                    if (!EL[D]) ERV[D] = r;
                    closenode(K[D]);
                } else {
                    DESYNC++;
                }
            } else if (c0 === 83 && (line.length === 1 || line.charCodeAt(1) === 9)) { // S
                startfile();
            } else if (c0 === 69 && (line.length === 1 || line.charCodeAt(1) === 9)) { // E
                const er = line.length > 2 ? Number(line.slice(2)) : 0;
                if (er > MAXROW) MAXROW = er;
                endfile();
            } else {
                DESYNC++;
            }
        }
    }
}

if (outFLines > 0) OUTF.write(outFArr.slice(0, outFLines).join("\n") + "\n");
OUTF.close();

// Append deferred Exit flow edges now that NN is final
for (let i = 0; i < flowExitSrc.length; i++) {
    addEdge(flowExitSrc[i], NN + flowExitIdx[i], flowExitType[i]);
}

// Build native SyntaxTree and aux Graph for this chunk
const tree = NN > 0
    ? SyntaxTree.fromParents({
        columns: {
            parent: aParent.subarray(0, NN),
            kind: aKind.subarray(0, NN),
            role: aRole.subarray(0, NN),
            tok: aLine.subarray(0, NN),
            tokEnd: aLine.subarray(0, NN),
            value: aFid.subarray(0, NN),
        },
        kinds,
        roles,
        path: new file.Path(ODIR + "/tree.st"),
    })
    : null;

const auxGraph = NE > 0
    ? buildGraph(eSrc.subarray(0, NE), eDst.subarray(0, NE), {
        directed: true,
        types: eType.subarray(0, NE),
        nodes: NN + exitId.length,
        path: new file.Path(ODIR + "/aux.gr"),
    })
    : null;

await saveChunk(ODIR, {
    nNodes: NN,
    nExits: exitId.length,
    tree,
    auxGraph,
    interner,
    nodeId: aNodeId.subarray(0, NN),
    flags: aFlags.subarray(0, NN),
    nameId: aNameId.subarray(0, NN),
    opId: aOpId.subarray(0, NN),
    ops,
    rootU: new Uint32Array(rootU),
    rootFileNo: new Uint32Array(rootFileNo),
    rootPathId: new Int32Array(rootPathId),
    exitId: new Uint32Array(exitId),
    exitFid: new Uint32Array(exitFid),
    bodySym: new Uint32Array(bodySym),
    bodyAst: new Uint32Array(bodyAst),
    entryAstSym: new Uint32Array(entryAstSym),
    entryAstId: new Uint32Array(entryAstId),
    entryExitSym: new Uint32Array(entryExitSym),
    entryExitId: new Uint32Array(entryExitId),
});

writeBin(ODIR + "/symtabs.bin", {
    Local: tblLocal,
    Param: tblParam,
    Memop: tblMemop,
    Alloc: tblAlloc,
    Lock: tblLock,
    ApiUse: tblApiUse,
    Secret: tblSecret,
    Cfg: tblCfg,
    Body: { sym: bodySym, ast: bodyAst },
});

if (cparseFailed) {
    sys.exit(1);
}
if (NSRC !== NLIST || NEND !== NLIST || DESYNC > 0) {
    const msg = `cg-ast: parse stream mismatch (sources=${NSRC} closed=${NEND} expected=${NLIST} desync=${DESYNC})\n`;
    const w = sys.stderr().getWriter();
    await w.write(msg);
    await w.close();
    sys.exit(3);
}
