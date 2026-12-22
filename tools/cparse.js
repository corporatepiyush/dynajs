// tools/cparse.js: macro-expanding C tokenizer, AST, event and symbol extractor.
// Usage: ./dynajs tools/cparse.js [-E|--ast|--symbols|--events] [--list FILE] [--tu] [-I DIR] [-D NAME[=V]] [-U NAME] [--predefine FILE] [--has FILE] [-j N] [-o OUT] [--stats] FILE|DIR...
// Exit 2 on a usage error, 1 on a read/parse-driver error.
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { SyntaxTree } from "dyna:mmapds";

// ============================================================================
// LUTs and static tables
// ============================================================================

const PERM_OFF = 0x20000000;
const MASK64 = 0xffffffffffffffffn;
const SIGN64 = 0x8000000000000000n;

// Character classification LUT for ASCII 0..127:
// 0 = other/punct, 1 = ident start [A-Za-z_$], 2 = digit [0-9], 3 = whitespace [ \t\r\f\v]
const CHAR_CLS = new Uint8Array(128);
const IS_ID_CONT = new Uint8Array(128);
const IS_ALNUM_US = new Uint8Array(128);
const IS_HEX = new Uint8Array(128);
const IS_OCT = new Uint8Array(128);
const IS_DIGIT = new Uint8Array(128);
const HEX_VAL = new Int8Array(128).fill(-1);

for (let i = 0; i < 128; i++) {
    if ((i >= 65 && i <= 90) || (i >= 97 && i <= 122) || i === 95 || i === 36) {
        CHAR_CLS[i] = 1;
        IS_ID_CONT[i] = 1;
        if (i !== 36) IS_ALNUM_US[i] = 1;
    } else if (i >= 48 && i <= 57) {
        CHAR_CLS[i] = 2;
        IS_ID_CONT[i] = 1;
        IS_ALNUM_US[i] = 1;
        IS_DIGIT[i] = 1;
        IS_HEX[i] = 1;
        HEX_VAL[i] = i - 48;
        if (i <= 55) IS_OCT[i] = 1;
    } else if (i === 32 || i === 9 || i === 13 || i === 12 || i === 11) {
        CHAR_CLS[i] = 3;
    }
    if (i >= 65 && i <= 70) { IS_HEX[i] = 1; HEX_VAL[i] = i - 55; }
    if (i >= 97 && i <= 102) { IS_HEX[i] = 1; HEX_VAL[i] = i - 87; }
}

// Interned single-char ASCII strings for fast punctuator emission
const ASCII_STR = new Array(128);
for (let i = 0; i < 128; i++) ASCII_STR[i] = String.fromCharCode(i);

// Precomputed indentation strings for --ast dump
const PADS = new Array(64);
for (let i = 0; i < 64; i++) PADS[i] = "  ".repeat(i);
function getPad(d) {
    while (PADS.length <= d) PADS.push("  ".repeat(PADS.length));
    return PADS[d];
}

const VALID_PASTE_PUNCT = new Set([
    "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "->", "##", "::",
    "<<=", ">>=", "...", "*=", "/=", "%=", "+=", "-=", "&=", "^=", "|=",
    "<:", ":>", "<%", "%>", "%:", "%:%:"
]);

const BINPREC = new Map([
    ["*", 10], ["/", 10], ["%", 10],
    ["+", 9], ["-", 9],
    ["<<", 8], [">>", 8],
    ["<", 7], [">", 7], ["<=", 7], [">=", 7],
    ["==", 6], ["!=", 6],
    ["&", 5], ["^", 4], ["|", 3], ["&&", 2], ["||", 1]
]);

const HASOP = new Set([
    "__has_include", "__has_include_next", "__has_embed", "__has_c_attribute",
    "__has_attribute", "__has_builtin", "__has_feature", "__has_extension",
    "__has_declspec_attribute", "__has_cpp_attribute", "__has_warning",
    "__is_identifier", "__is_target_arch", "__is_target_os", "__is_target_vendor",
    "__is_target_environment", "__has_constexpr_builtin", "__building_module"
]);

const DYNAMIC = new Set(["__LINE__", "__FILE__", "__COUNTER__", "_Pragma"]);

const ESC = new Map([
    ["n", 10], ["t", 9], ["r", 13], ["a", 7], ["b", 8], ["f", 12], ["v", 11], ["e", 27]
]);

const DIG = new Map([["<:", "["], [":>", "]"], ["<%", "{"], ["%>", "}"]]);
const BRKT = new Set(["(", "[", "{", ")", "]", "}", "<:", ":>", "<%", "%>"]);

const SPEC = new Set([
    "void", "char", "short", "int", "long", "float", "double", "signed", "unsigned",
    "_Bool", "bool", "_Complex", "_Imaginary", "__int128", "__int128_t", "__uint128_t",
    "__signed__", "__signed", "__builtin_va_list", "_Float16", "__fp16", "_Float32",
    "_Float64", "__float128", "_Decimal32", "_Decimal64", "_Decimal128"
]);

const QUAL = new Set([
    "const", "volatile", "restrict", "__const", "__const__", "__volatile__", "__volatile",
    "__restrict", "__restrict__", "_Nonnull", "_Nullable", "_Null_unspecified",
    "__unused", "__single", "__unsafe_indexable"
]);

const STOR = new Set([
    "typedef", "extern", "static", "auto", "register", "_Thread_local", "thread_local",
    "__thread", "inline", "__inline", "__inline__", "__forceinline", "_Noreturn",
    "noreturn", "constexpr", "__extension__"
]);

const MIDDLE = new Set(["=", ",", "(", "+"]);
const CLOSER = new Set([")", ",", ";", "]", ":", "}"]);
const ATTR = new Set(["__attribute__", "__declspec", "__attribute", "_Alignas", "alignas", "__asm__", "__asm", "asm", "["]);

const PRIM = new Set([
    "size_t", "ssize_t", "ptrdiff_t", "intptr_t", "uintptr_t", "charptr_t", "nullptr_t",
    "max_align_t", "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t",
    "uint32_t", "uint64_t", "char8_t", "char16_t", "char32_t", "char64_t"
]);

const SEMI = new Set([
    "expression_statement", "declaration", "return_statement", "break_statement",
    "continue_statement", "goto_statement", "do_statement", "field_declaration", "type_definition"
]);

const ASSIGN = new Set(["=", "*=", "/=", "%=", "+=", "-=", "<<=", ">>=", "&=", "^=", "|="]);

const KEYW = new Set([
    "if", "else", "while", "for", "do", "switch", "case", "default", "return", "break",
    "continue", "goto", "sizeof", "struct", "union", "enum", "typeof", "__typeof__",
    "typeof_unqual", "__typeof", "_Atomic", "_Alignas", "alignas", "_Alignof", "alignof",
    "__alignof__", "_Static_assert", "static_assert", "_Generic", "asm", "__asm__",
    "__asm", "__attribute__", "__declspec", "_BitInt", "true", "false", "nullptr"
]);

const R1 = new Map([
    ["while_statement", "condition"], ["switch_statement", "condition"], ["do_statement", "body"],
    ["assignment_expression", "left"], ["binary_expression", "left"], ["init_declarator", "declarator"],
    ["call_expression", "function"], ["subscript_expression", "argument"], ["field_expression", "argument"],
    ["unary_expression", "argument"], ["pointer_expression", "argument"], ["update_expression", "argument"],
    ["cast_expression", "type"], ["compound_literal_expression", "type"], ["pointer_declarator", "declarator"],
    ["enumerator", "value"], ["initializer_pair", "value"]
]);

const R2 = new Map([
    ["while_statement", "body"], ["switch_statement", "body"], ["do_statement", "condition"],
    ["assignment_expression", "right"], ["binary_expression", "right"], ["init_declarator", "value"],
    ["call_expression", "arguments"], ["subscript_expression", "index"], ["field_expression", "argument"],
    ["unary_expression", "argument"], ["pointer_expression", "argument"], ["update_expression", "argument"],
    ["cast_expression", "value"], ["compound_literal_expression", "value"], ["pointer_declarator", "declarator"],
    ["enumerator", "value"], ["initializer_pair", "value"]
]);

const RCLS = new Map([
    ["if_statement", 1], ["for_statement", 2], ["conditional_expression", 3],
    ["sizeof_expression", 4], ["array_declarator", 5], ["function_declarator", 6],
    ["case_statement", 7], ["struct_specifier", 8], ["union_specifier", 8],
    ["enum_specifier", 8], ["declaration", 9], ["type_definition", 9],
    ["function_definition", 9], ["parameter_declaration", 9], ["field_declaration", 9],
    ["type_descriptor", 9]
]);

const ISDECL = new Set([
    "pointer_declarator", "abstract_pointer_declarator", "array_declarator",
    "abstract_array_declarator", "function_declarator", "abstract_function_declarator",
    "parenthesized_declarator", "abstract_parenthesized_declarator", "init_declarator",
    "attributed_declarator"
]);

const ABSK = new Set(["pointer_declarator", "array_declarator", "function_declarator", "parenthesized_declarator"]);
const NOIDS = new Set(["parameter_list", "compound_statement", "initializer_list", "argument_list"]);
const LEAFK = new Set(["number_literal", "primitive_type", "null", "identifier", "type_identifier", "char_literal", "string_literal"]);
const TAILK = new Set(["field_expression", "update_expression", "array_declarator", "abstract_array_declarator", "struct_specifier", "union_specifier", "enum_specifier", "goto_statement"]);
const GAPOP = new Set(["(", ")", ";", "?", ":", "[", "{", "__attribute__"]);
const GAPK = new Set(["initializer_pair", "field_expression", "labeled_statement", "goto_statement", "struct_specifier", "union_specifier", "enum_specifier", "enumerator"]);

const RE_FRAG_INC = /\.(inc|def|tbl)(\.[ch])?$/;
const RE_INC_CH = /\.inc\.[ch]$/;
const RE_STR_MACRO = /^([A-Z_][A-Z0-9_]+|(PRI|SCN)[A-Za-z0-9]+)$/;
const RE_UPPER_MACRO = /^[A-Z_][A-Z0-9_]+$/;
const RE_QUOTED = /["'].*["']/;
const RE_CTRL_WS = /[\t\r\n]/g;

// ============================================================================
// Growable TypedArray helpers
// ============================================================================

function growU8(a, minCap) {
    let cap = a.length;
    while (cap < minCap) cap <<= 1;
    const n = new Uint8Array(cap);
    n.set(a);
    return n;
}

function growI32(a, minCap) {
    let cap = a.length;
    while (cap < minCap) cap <<= 1;
    const n = new Int32Array(cap);
    n.set(a);
    return n;
}

// ============================================================================
// 64-bit Preprocessor Integer Arithmetic (BigInt)
// ============================================================================

function numParse(s) {
    let t = s.toLowerCase();
    if (t.indexOf("'") >= 0) t = t.replace(/'/g, "");
    let u = false;
    let base = 10;
    if (t.startsWith("0x")) { base = 16; t = t.slice(2); }
    else if (t.startsWith("0b")) { base = 2; t = t.slice(2); }
    else if (t.length > 1 && t.charCodeAt(0) === 48 && t.charCodeAt(1) >= 48 && t.charCodeAt(1) <= 55) { base = 8; }
    t = t.replace(/(wb|l|z)+$/, "");
    if (t.indexOf("u") >= 0) { u = true; t = t.replace(/(u|wb|l|z)+$/, ""); }
    t = t.replace(/(u|wb|l|z)+$/, "");
    const bBase = BigInt(base);
    let v = 0n;
    for (let i = 0; i < t.length; i++) {
        const ch = t.charCodeAt(i);
        const d = ch < 128 ? HEX_VAL[ch] : -1;
        if (d < 0 || d >= base) break;
        v = (v * bBase + BigInt(d)) & MASK64;
    }
    if (v >= SIGN64) u = true;
    return { u, v };
}

function numFromInt(n) {
    return { u: false, v: BigInt(n) & MASK64 };
}

function numBool(c) {
    return { u: false, v: c ? 1n : 0n };
}

function numAdd(a, b) {
    return { u: a.u || b.u, v: (a.v + b.v) & MASK64 };
}

function numSub(a, b) {
    return { u: a.u || b.u, v: (a.v - b.v) & MASK64 };
}

function numMul(a, b) {
    return { u: a.u || b.u, v: (a.v * b.v) & MASK64 };
}

function numInv(a) {
    return { u: a.u, v: (~a.v) & MASK64 };
}

function numNeg(a) {
    return { u: a.u, v: (-a.v) & MASK64 };
}

function numCmp(a, b) {
    if (a.u || b.u) return a.v < b.v ? -1 : a.v > b.v ? 1 : 0;
    const sa = BigInt.asIntN(64, a.v);
    const sb = BigInt.asIntN(64, b.v);
    return sa < sb ? -1 : sa > sb ? 1 : 0;
}

function numShift(a, b, left) {
    const n = b.v & 63n;
    if (left) return { u: a.u, v: (a.v << n) & MASK64 };
    if (a.u) return { u: true, v: a.v >> n };
    return { u: false, v: (BigInt.asIntN(64, a.v) >> n) & MASK64 };
}

function numBits(a, b, op) {
    const u = a.u || b.u;
    if (op === "&") return { u, v: a.v & b.v };
    if (op === "|") return { u, v: a.v | b.v };
    return { u, v: a.v ^ b.v };
}

function numDivMod(a, b, mod) {
    const u = a.u || b.u;
    if (b.v === 0n) return { u, v: 0n };
    if (u) return { u: true, v: mod ? a.v % b.v : a.v / b.v };
    const sa = BigInt.asIntN(64, a.v);
    const sb = BigInt.asIntN(64, b.v);
    const r = mod ? sa % sb : sa / sb;
    return { u: false, v: r & MASK64 };
}

function ppCharValue(s, plain) {
    const n = s.length;
    let v = 0;
    let k = 0;
    for (let i = 0; i < n; i++) {
        let ch = s.charCodeAt(i);
        let e = 0;
        if (ch === 92 /*\*/) {
            i++;
            if (i >= n) break;
            const c = s[i];
            if (c === "x") {
                e = 0;
                while (i + 1 < n) {
                    const nc = s.charCodeAt(i + 1);
                    if (nc >= 128 || !IS_HEX[nc]) break;
                    e = e * 16 + HEX_VAL[nc];
                    i++;
                }
            } else if (c >= "0" && c <= "7") {
                e = c.charCodeAt(0) - 48;
                while (i + 1 < n) {
                    const nc = s.charCodeAt(i + 1);
                    if (nc >= 128 || !IS_OCT[nc]) break;
                    e = e * 8 + (nc - 48);
                    i++;
                }
            } else if (ESC.has(c)) {
                e = ESC.get(c);
            } else {
                e = c.charCodeAt(0);
            }
        } else {
            e = ch;
        }
        v = v * 256 + e;
        k++;
    }
    if (plain && k === 1 && v > 127) return numFromInt(v - 256);
    return numFromInt(v >>> 0);
}

// ============================================================================
// CParser Engine (per-worker instance)
// ============================================================================

export class CParser {
    constructor(opts) {
        this.mode = opts.mode || "symbols";
        this.tuMode = !!opts.tu;
        this.incDir = opts.incDir || [];
        this.defs = opts.defs || [];
        this.undefs = opts.undefs || [];
        this.preFile = opts.preFile || "";
        this.hasFile = opts.hasFile || "";
        this.suppressDiag = !!opts.suppressDiag;

        // Permanent token arena (IDs = PERM_OFF + idx, idx >= 1)
        this.pCap = 16384;
        this.NH = 0;
        this.P_TT = [""];
        this.P_TK = new Uint8Array(this.pCap);
        this.P_TS = new Uint8Array(this.pCap);
        this.P_TL = new Int32Array(this.pCap);
        this.P_TF = new Int32Array(this.pCap);

        // Ephemeral token arena (IDs = idx, idx >= 1)
        this.eCap = 16384;
        this.NP = 0;
        this.E_TT = [""];
        this.E_TK = new Uint8Array(this.eCap);
        this.E_TS = new Uint8Array(this.eCap);
        this.E_TL = new Int32Array(this.eCap);
        this.E_TF = new Int32Array(this.eCap);
        this.E_TH = new Int32Array(this.eCap);
        this.E_TM = [""];
        this.E_TE = new Int32Array(this.eCap);

        // Permanent macro body instructions (IDs = PERM_OFF + idx)
        this.pbCap = 8192;
        this.NBP = 0;
        this.PB_OP = new Uint8Array(this.pbCap);
        this.PB_ARG = new Int32Array(this.pbCap);
        this.PB_TK = new Int32Array(this.pbCap);

        // Ephemeral macro body instructions (IDs = idx)
        this.ebCap = 4096;
        this.NB = 0;
        this.EB_OP = new Uint8Array(this.ebCap);
        this.EB_ARG = new Int32Array(this.ebCap);
        this.EB_TK = new Int32Array(this.ebCap);

        // Define cache for permanent #define tokens: lo -> { name, fn, np, va, b, e }
        this.DC = new Map();

        // Hidesets
        this.HSS = ["|"];
        this.HSN = new Map([["|", 0]]);
        this.HSA = new Map();
        this.HSU = new Map();
        this.HSI = new Map();

        // File table & caches
        this.NF = 0;
        this.FNAME = [""];
        this.FID = new Map();       // path -> fid (permanent)
        this.FCOMPACT = new Set();  // fids storing directive-only permanent tokens
        this.LLO = [null];          // fid -> Int32Array (1-based)
        this.LHI = [null];          // fid -> Int32Array (1-based)
        this.NL = [0];              // fid -> number of logical lines
        this.DLINE = [null];        // fid -> Int32Array of directive line numbers
        this.DIDX = [null];         // fid -> Map<lineNo, dIdx>
        this.DN = [0];              // fid -> directive count
        this.JMP = new Map();       // tokId -> target lineNo
        this.GUARD = new Map();     // fid -> guard macro name
        this.EX = new Map();        // path -> boolean
        this.RES = new Map();       // "name\0from\0nxt" -> resolved path
        this.HAS = new Map();       // "op key" -> number

        // Preprocessor per-TU state
        this.MAC = new Map();       // name -> { fn, np, va, b, e }
        this.ONCE = new Set();
        this.IFD = 0;
        this.IFP = new Uint8Array(256);
        this.IFT = new Uint8Array(256);
        this.ON = 1;
        this.ST = new Int32Array(4096);
        this.SP = 0;
        this.FL = 0;
        this.SRCOK = 1;
        this.COUNTER = 0;
        this.BRSEEN = 0;
        this.BRDEPTH = 0;
        this.CF = 0;
        this.CL = 0;
        this.CP = 1;
        this.CE = 0;
        this.EMIT = 0;
        this.INCOND = 0;
        this.LINEADJ = 0;
        this.INCDEPTH = 0;
        this.INCFATAL = 0;
        this.LEXN = 0;
        this.UNITLINES = 0;
        this.OUT = new Int32Array(16384);
        this.NOUT = 0;
        this.IP = 0;
        this.IN = 0;

        // C Parser state
        this.GT = new Set();        // typedefs discovered from headers / top-level
        this.PT = [""];
        this.PK = new Uint8Array(16384);
        this.MATCH = this.mode === "events" ? new Int32Array(16384) : null;
        this.N = 0;
        this.P = 1;
        this.NN = 0;
        this.nCap = 16384;
        this.NK = [""];
        this.NBEG = new Int32Array(this.nCap);
        this.NC = new Int32Array(this.nCap);
        this.NZ = new Int32Array(this.nCap);
        this.NX = new Int32Array(this.nCap);
        this.NV = [null];
        this.TD = new Map();
        this.VAR = new Map();
        this.UNDO_NAME = [];
        this.UNDO_VAR = new Uint8Array(1024);
        this.UNDO_TD = new Uint8Array(1024);
        this.NU = 0;
        this.CURFN = "";
        this.NERR = 0;
        this.TYPECTX = 0;
        this.FLAGS = "";
        this.DNAME = "";
        this.DTOK = 0;
        this.DFN = 0;
        this.PLIST = 0;

        // Rows, diagnostics, stats
        this.ROW = [];
        this.DIAG = [];
        this.tokens = 0;
        this.nodes = 0;
        this.perrs = 0;
        this.badfiles = 0;
        this.nmiss = 0;
        this.failed = 0;
        this.PREID = 0;

        this.setup();
    }

    // ---- Token accessors ----

    tokText(t) { return t >= PERM_OFF ? this.P_TT[t - PERM_OFF] : this.E_TT[t]; }
    tokKind(t) { return t >= PERM_OFF ? this.P_TK[t - PERM_OFF] : this.E_TK[t]; }
    tokSp(t)   { return t >= PERM_OFF ? this.P_TS[t - PERM_OFF] : this.E_TS[t]; }
    tokLine(t) { return t >= PERM_OFF ? this.P_TL[t - PERM_OFF] : this.E_TL[t]; }
    tokFid(t)  { return t >= PERM_OFF ? this.P_TF[t - PERM_OFF] : this.E_TF[t]; }
    tokHs(t)   { return t >= PERM_OFF ? 0 : this.E_TH[t]; }
    tokMac(t)  { return t >= PERM_OFF ? "" : this.E_TM[t]; }
    tokEnd(t)  { return t >= PERM_OFF ? 0 : this.E_TE[t]; }

    ensurePerm(need) {
        if (need >= this.pCap) {
            this.pCap = Math.max(this.pCap << 1, need + 1024);
            this.P_TK = growU8(this.P_TK, this.pCap);
            this.P_TS = growU8(this.P_TS, this.pCap);
            this.P_TL = growI32(this.P_TL, this.pCap);
            this.P_TF = growI32(this.P_TF, this.pCap);
        }
    }

    ensureEphem(need) {
        if (need >= this.eCap) {
            this.eCap = Math.max(this.eCap << 1, need + 1024);
            this.E_TK = growU8(this.E_TK, this.eCap);
            this.E_TS = growU8(this.E_TS, this.eCap);
            this.E_TL = growI32(this.E_TL, this.eCap);
            this.E_TF = growI32(this.E_TF, this.eCap);
            this.E_TH = growI32(this.E_TH, this.eCap);
            this.E_TE = growI32(this.E_TE, this.eCap);
        }
    }

    pushOut(tok) {
        const n = ++this.NOUT;
        if (n >= this.OUT.length) this.OUT = growI32(this.OUT, n + 1024);
        this.OUT[n] = tok;
    }

    pushST(tok) {
        const sp = ++this.SP;
        if (sp >= this.ST.length) this.ST = growI32(this.ST, sp + 256);
        this.ST[sp] = tok;
    }

    ppNewTok(text, kind, sp, line, fid, hs, mac) {
        const id = ++this.NP;
        if (id >= this.eCap) this.ensureEphem(id);
        this.E_TT[id] = text;
        this.E_TK[id] = kind;
        this.E_TS[id] = sp;
        this.E_TL[id] = line;
        this.E_TF[id] = fid;
        this.E_TH[id] = hs;
        this.E_TM[id] = mac;
        this.E_TE[id] = 0;
        return id;
    }

    ppCopy(t) {
        const id = ++this.NP;
        if (id >= this.eCap) this.ensureEphem(id);
        if (t >= PERM_OFF) {
            const p = t - PERM_OFF;
            this.E_TT[id] = this.P_TT[p];
            this.E_TK[id] = this.P_TK[p];
            this.E_TS[id] = this.P_TS[p];
            this.E_TL[id] = this.P_TL[p];
            this.E_TF[id] = this.P_TF[p];
            this.E_TH[id] = 0;
            this.E_TM[id] = "";
            this.E_TE[id] = 0;
        } else {
            this.E_TT[id] = this.E_TT[t];
            this.E_TK[id] = this.E_TK[t];
            this.E_TS[id] = this.E_TS[t];
            this.E_TL[id] = this.E_TL[t];
            this.E_TF[id] = this.E_TF[t];
            this.E_TH[id] = this.E_TH[t];
            this.E_TM[id] = this.E_TM[t];
            this.E_TE[id] = this.E_TE[t];
        }
        return id;
    }

    // ---- Setup ----

    setup() {
        if (this.hasFile !== "") {
            try {
                const txt = file.readFile(this.hasFile);
                const lines = txt.split("\n");
                for (let i = 0; i < lines.length; i++) {
                    const line = lines[i];
                    if (!line) continue;
                    const tab = line.indexOf("\t");
                    if (tab >= 0) this.HAS.set(line.slice(0, tab), line.slice(tab + 1));
                }
            } catch { /* ignore */ }
        }
        let s = "";
        if (this.preFile !== "") {
            try { s = file.readFile(this.preFile); } catch { s = ""; }
        }
        for (let i = 0; i < this.defs.length; i++) {
            const d = this.defs[i];
            const k = d.indexOf("=");
            s += "\n#define " + (k >= 0 ? d.slice(0, k) + " " + d.slice(k + 1) : d + " 1");
        }
        for (let i = 0; i < this.undefs.length; i++) {
            s += "\n#undef " + this.undefs[i];
        }
        if (s !== "") {
            this.PREID = this.ppLoadText("<predefine>", s + "\n", true);
        }
    }

    // ---- Single-pass LUT C Lexer ----

    lexText(s, fid, perm) {
        const slen = s.length;
        if (slen === 0) {
            this.LEXN = 0;
            return { lo: new Int32Array(1), hi: new Int32Array(1), nl: 0 };
        }
        const loArr = [0];
        const hiArr = [0];
        let nl = 0;
        let open = false;
        let incom = false;
        let id = perm ? this.NH : this.NP;
        const baseOff = perm ? PERM_OFF : 0;

        let pos = 0;
        let rawLine = 0;
        let done = false;

        let cap = perm ? this.pCap : this.eCap;
        let TT = perm ? this.P_TT : this.E_TT;
        let TK = perm ? this.P_TK : this.E_TK;
        let TS = perm ? this.P_TS : this.E_TS;
        let TL = perm ? this.P_TL : this.E_TL;
        let TF = perm ? this.P_TF : this.E_TF;
        let TH = perm ? null : this.E_TH;
        let TM = perm ? null : this.E_TM;
        let TE = perm ? null : this.E_TE;

        while (!done) {
            rawLine++;
            const ln = rawLine;
            let nlPos = s.indexOf("\n", pos);
            let line = s;
            let idx = pos;
            let len;
            if (nlPos < 0) {
                len = slen;
                done = true;
            } else {
                len = nlPos;
                pos = nlPos + 1;
                // Handle line splicing: \\[ \t\r]*$
                if (len > idx) {
                    let end = len - 1;
                    while (end >= idx) {
                        const ch = s.charCodeAt(end);
                        if (ch === 32 || ch === 9 || ch === 13) end--;
                        else break;
                    }
                    if (end >= idx && s.charCodeAt(end) === 92 /*\*/) {
                        let spliced = s.slice(idx, end);
                        while (!done) {
                            rawLine++;
                            nlPos = s.indexOf("\n", pos);
                            if (nlPos < 0) {
                                spliced += s.slice(pos);
                                done = true;
                            } else {
                                spliced += s.slice(pos, nlPos);
                                pos = nlPos + 1;
                            }
                            if (done) break;
                            let e2 = spliced.length - 1;
                            while (e2 >= 0) {
                                const ch = spliced.charCodeAt(e2);
                                if (ch === 32 || ch === 9 || ch === 13) e2--;
                                else break;
                            }
                            if (e2 >= 0 && spliced.charCodeAt(e2) === 92 /*\*/) {
                                spliced = spliced.slice(0, e2);
                            } else break;
                        }
                        line = spliced;
                        idx = 0;
                        len = spliced.length;
                    }
                }
            }

            if (incom) {
                const p = line.indexOf("*/", idx);
                if (p < 0 || p >= len) continue;
                idx = p + 2;
                incom = false;
            }

            let sp = 1;
            while (idx < len) {
                // Skip whitespace
                let c = line.charCodeAt(idx);
                if (CHAR_CLS[c] === 3) {
                    sp = 1;
                    idx++;
                    while (idx < len) {
                        c = line.charCodeAt(idx);
                        if (CHAR_CLS[c] === 3) idx++;
                        else break;
                    }
                    if (idx >= len) break;
                }

                let kind = 5;
                let text = "";

                if (CHAR_CLS[c] === 1 || c >= 128) {
                    // Check prefixed string/char literal: u8"...", u"...", U"...", L"..." (and '...')
                    let qpos = -1;
                    if (c === 117 /*u*/) {
                        if (idx + 2 < len && line.charCodeAt(idx + 1) === 56 /*8*/ && (line.charCodeAt(idx + 2) === 34 || line.charCodeAt(idx + 2) === 39)) {
                            qpos = idx + 2;
                        } else if (idx + 1 < len && (line.charCodeAt(idx + 1) === 34 || line.charCodeAt(idx + 1) === 39)) {
                            qpos = idx + 1;
                        }
                    } else if ((c === 85 /*U*/ || c === 76 /*L*/) && idx + 1 < len && (line.charCodeAt(idx + 1) === 34 || line.charCodeAt(idx + 1) === 39)) {
                        qpos = idx + 1;
                    }

                    let matchedLit = false;
                    if (qpos >= 0) {
                        const q = line.charCodeAt(qpos);
                        let j = qpos + 1;
                        while (j < len) {
                            const ch = line.charCodeAt(j);
                            if (ch === 92 /*\*/) { j += 2; continue; }
                            if (ch === q) {
                                text = line.slice(idx, j + 1);
                                kind = q === 34 ? 3 : 4;
                                idx = j + 1;
                                matchedLit = true;
                                break;
                            }
                            j++;
                        }
                    }

                    if (!matchedLit) {
                        let j = idx + 1;
                        while (j < len) {
                            const ch = line.charCodeAt(j);
                            if (IS_ID_CONT[ch]) { j++; continue; }
                            if (ch >= 128) { j++; continue; }
                            if (ch === 92 /*\*/ && j + 2 < len) {
                                const c2 = line.charCodeAt(j + 1);
                                const c3 = line.charCodeAt(j + 2);
                                if ((c2 === 117 || c2 === 85) && c3 < 128 && IS_HEX[c3]) {
                                    j += 3;
                                    while (j < len) {
                                        const hc = line.charCodeAt(j);
                                        if (hc < 128 && IS_HEX[hc]) j++;
                                        else break;
                                    }
                                    continue;
                                }
                            }
                            break;
                        }
                        text = line.slice(idx, j);
                        kind = 1;
                        idx = j;
                    }
                } else if (CHAR_CLS[c] === 2) {
                    // pp-number
                    let j = idx + 1;
                    while (j < len) {
                        const ch = line.charCodeAt(j);
                        if ((ch === 101 || ch === 69 || ch === 112 || ch === 80) && j + 1 < len) {
                            const nch = line.charCodeAt(j + 1);
                            if (nch === 43 || nch === 45) { j += 2; continue; }
                        }
                        if (ch === 39 /*'*/ && j + 1 < len) {
                            const nch = line.charCodeAt(j + 1);
                            if (nch < 128 && IS_ALNUM_US[nch]) { j += 2; continue; }
                        }
                        if ((ch < 128 && IS_ALNUM_US[ch]) || ch === 46 /*.*/) { j++; continue; }
                        break;
                    }
                    text = line.slice(idx, j);
                    kind = 2;
                    idx = j;
                } else if (c === 47 /*/*/) {
                    const c2 = idx + 1 < len ? line.charCodeAt(idx + 1) : 0;
                    if (c2 === 47 /*/*/) break; // // comment
                    if (c2 === 42 /***/) {
                        const p = line.indexOf("*/", idx + 2);
                        if (p < 0 || p >= len) { incom = true; break; }
                        idx = p + 2;
                        sp = 1;
                        continue;
                    }
                    if (c2 === 61 /*=*/) { text = "/="; idx += 2; }
                    else { text = "/"; idx++; }
                    kind = 5;
                } else if (c === 34 /*"*/ || c === 39 /*'*/) {
                    let j = idx + 1;
                    let found = false;
                    while (j < len) {
                        const ch = line.charCodeAt(j);
                        if (ch === 92 /*\*/) { j += 2; continue; }
                        if (ch === c) {
                            text = line.slice(idx, j + 1);
                            kind = c === 34 ? 3 : 4;
                            idx = j + 1;
                            found = true;
                            break;
                        }
                        j++;
                    }
                    if (!found) {
                        text = ASCII_STR[c];
                        kind = 5;
                        idx++;
                    }
                } else if (c === 46 /*.*/) {
                    const c2 = idx + 1 < len ? line.charCodeAt(idx + 1) : 0;
                    if (c2 >= 48 && c2 <= 57) {
                        let j = idx + 2;
                        while (j < len) {
                            const ch = line.charCodeAt(j);
                            if ((ch === 101 || ch === 69 || ch === 112 || ch === 80) && j + 1 < len) {
                                const nch = line.charCodeAt(j + 1);
                                if (nch === 43 || nch === 45) { j += 2; continue; }
                            }
                            if (ch === 39 && j + 1 < len) {
                                const nch = line.charCodeAt(j + 1);
                                if (nch < 128 && IS_ALNUM_US[nch]) { j += 2; continue; }
                            }
                            if ((ch < 128 && IS_ALNUM_US[ch]) || ch === 46) { j++; continue; }
                            break;
                        }
                        text = line.slice(idx, j);
                        kind = 2;
                        idx = j;
                    } else if (c2 === 46 && idx + 2 < len && line.charCodeAt(idx + 2) === 46) {
                        text = "...";
                        idx += 3;
                    } else {
                        text = ".";
                        idx++;
                    }
                } else {
                    const c2 = idx + 1 < len ? line.charCodeAt(idx + 1) : 0;
                    switch (c) {
                    case 45: // -
                        if (c2 === 62) { text = "->"; idx += 2; }
                        else if (c2 === 45) { text = "--"; idx += 2; }
                        else if (c2 === 61) { text = "-="; idx += 2; }
                        else { text = "-"; idx++; }
                        break;
                    case 43: // +
                        if (c2 === 43) { text = "++"; idx += 2; }
                        else if (c2 === 61) { text = "+="; idx += 2; }
                        else { text = "+"; idx++; }
                        break;
                    case 60: // <
                        if (c2 === 60) {
                            if (idx + 2 < len && line.charCodeAt(idx + 2) === 61) { text = "<<="; idx += 3; }
                            else { text = "<<"; idx += 2; }
                        } else if (c2 === 61) { text = "<="; idx += 2; }
                        else if (c2 === 58) { text = "<:"; idx += 2; }
                        else if (c2 === 37) { text = "<%"; idx += 2; }
                        else { text = "<"; idx++; }
                        break;
                    case 62: // >
                        if (c2 === 62) {
                            if (idx + 2 < len && line.charCodeAt(idx + 2) === 61) { text = ">>="; idx += 3; }
                            else { text = ">>"; idx += 2; }
                        } else if (c2 === 61) { text = ">="; idx += 2; }
                        else { text = ">"; idx++; }
                        break;
                    case 61: // =
                        if (c2 === 61) { text = "=="; idx += 2; }
                        else { text = "="; idx++; }
                        break;
                    case 33: // !
                        if (c2 === 61) { text = "!="; idx += 2; }
                        else { text = "!"; idx++; }
                        break;
                    case 38: // &
                        if (c2 === 38) { text = "&&"; idx += 2; }
                        else if (c2 === 61) { text = "&="; idx += 2; }
                        else { text = "&"; idx++; }
                        break;
                    case 124: // |
                        if (c2 === 124) { text = "||"; idx += 2; }
                        else if (c2 === 61) { text = "|="; idx += 2; }
                        else { text = "|"; idx++; }
                        break;
                    case 42: // *
                        if (c2 === 61) { text = "*="; idx += 2; }
                        else { text = "*"; idx++; }
                        break;
                    case 37: // %
                        if (c2 === 58 && idx + 3 < len && line.charCodeAt(idx + 2) === 37 && line.charCodeAt(idx + 3) === 58) {
                            text = "%:%:"; idx += 4;
                        } else if (c2 === 61) { text = "%="; idx += 2; }
                        else if (c2 === 62) { text = "%>"; idx += 2; }
                        else if (c2 === 58) { text = "%:"; idx += 2; }
                        else { text = "%"; idx++; }
                        break;
                    case 94: // ^
                        if (c2 === 61) { text = "^="; idx += 2; }
                        else { text = "^"; idx++; }
                        break;
                    case 35: // #
                        if (c2 === 35) { text = "##"; idx += 2; }
                        else { text = "#"; idx++; }
                        break;
                    case 58: // :
                        if (c2 === 58) { text = "::"; idx += 2; }
                        else if (c2 === 62) { text = ":>"; idx += 2; }
                        else { text = ":"; idx++; }
                        break;
                    default:
                        text = ASCII_STR[c];
                        idx++;
                        break;
                    }
                }

                id++;
                if (!open) { open = true; nl++; loArr.push(baseOff + id); }
                if (id >= cap) {
                    if (perm) {
                        this.ensurePerm(id);
                        cap = this.pCap;
                        TK = this.P_TK; TS = this.P_TS; TL = this.P_TL; TF = this.P_TF;
                    } else {
                        this.ensureEphem(id);
                        cap = this.eCap;
                        TK = this.E_TK; TS = this.E_TS; TL = this.E_TL; TF = this.E_TF;
                        TH = this.E_TH; TE = this.E_TE;
                    }
                }
                TT[id] = text;
                TK[id] = kind;
                TS[id] = sp;
                TL[id] = ln;
                TF[id] = fid;
                if (!perm) {
                    TH[id] = 0;
                    TM[id] = "";
                    TE[id] = 0;
                }
                sp = 0;
            }

            if (open && !incom) {
                hiArr.push(baseOff + id);
                open = false;
            }
        }

        if (open) hiArr.push(baseOff + id);
        this.LEXN = rawLine;
        if (perm) this.NH = id;
        else this.NP = id;
        return { lo: Int32Array.from(loArr), hi: Int32Array.from(hiArr), nl };
    }

    // ---- Hidesets ----

    ppHsid(s) {
        let id = this.HSN.get(s);
        if (id === undefined) {
            id = this.HSS.length;
            this.HSS.push(s);
            this.HSN.set(s, id);
        }
        return id;
    }

    ppHsAdd(h, name) {
        const cur = this.HSS[h];
        if (cur.indexOf("|" + name + "|") >= 0) return h;
        const k = h + "\0" + name;
        let r = this.HSA.get(k);
        if (r === undefined) {
            r = this.ppHsid(cur + name + "|");
            this.HSA.set(k, r);
        }
        return r;
    }

    ppHsUnion(a, b) {
        if (a === b || !b) return a;
        if (!a) return b;
        const k = a * 1048576 + b;
        let r = this.HSU.get(k);
        if (r === undefined) {
            const p = this.HSS[b].split("|");
            r = a;
            for (let i = 1; i < p.length - 1; i++) r = this.ppHsAdd(r, p[i]);
            this.HSU.set(k, r);
        }
        return r;
    }

    ppHsInter(a, b) {
        if (a === b) return a;
        if (!a || !b) return 0;
        const k = a * 1048576 + b;
        let r = this.HSI.get(k);
        if (r === undefined) {
            const p = this.HSS[a].split("|");
            const sb = this.HSS[b];
            r = 0;
            for (let i = 1; i < p.length - 1; i++) {
                if (sb.indexOf("|" + p[i] + "|") >= 0) r = this.ppHsAdd(r, p[i]);
            }
            this.HSI.set(k, r);
        }
        return r;
    }

    // ---- Preprocessor ----

    ppReset() {
        this.MAC.clear();
        this.ONCE.clear();
        this.NB = 0;
        this.IFD = 0;
        this.ON = 1;
        this.SP = 0;
        this.FL = 0;
        this.SRCOK = 1;
        this.COUNTER = 0;
        this.BRSEEN = 0;
        this.BRDEPTH = 0;
    }

    ppDiag(t, msg) {
        this.DIAG.push(this.FNAME[this.tokFid(t)] + ":" + this.tokLine(t) + ": " + msg);
    }

    ppDefine(lo, hi) {
        const cached = this.DC.get(lo);
        if (cached !== undefined) {
            const name = cached.name;
            if (this.MAC.has(name) && this.FNAME[this.tokFid(lo)] === "<predefine>") return;
            this.MAC.set(name, cached);
            return;
        }
        if (lo < PERM_OFF || lo > hi || this.tokKind(lo) !== 1) {
            this.ppCompile(lo, hi, false);
            return;
        }
        const name = this.tokText(lo);
        if (this.MAC.has(name) && this.FNAME[this.tokFid(lo)] === "<predefine>") return;
        const m = this.ppCompile(lo, hi, true);
        if (m) this.DC.set(lo, m);
    }

    ppCompile(lo, hi, perm) {
        if (lo > hi || this.tokKind(lo) !== 1) {
            this.ppDiag(lo, "macro name missing");
            return null;
        }
        const name = this.tokText(lo);
        let i = lo + 1;
        let fn = 0;
        let np = 0;
        let va = 0;
        const param = new Map();
        if (i <= hi && this.tokText(i) === "(" && !this.tokSp(i)) {
            fn = 1;
            for (i++; i <= hi && this.tokText(i) !== ")"; i++) {
                const t = this.tokText(i);
                if (t === ",") continue;
                if (t === "...") {
                    va = 1;
                    const prev = this.tokText(i - 1);
                    if (prev === "(" || prev === ",") param.set("__VA_ARGS__", ++np);
                } else {
                    param.set(t, ++np);
                }
            }
            i++;
        }
        if (this.MAC.has(name) && this.FNAME[this.tokFid(lo)] === "<predefine>") return null;

        const baseOff = perm ? PERM_OFF : 0;
        let nb = perm ? this.NBP : this.NB;
        const bStart = baseOff + nb + 1;
        const start = i;

        const emitOp = (op, arg, tk) => {
            nb++;
            if (perm) {
                if (nb >= this.pbCap) {
                    this.pbCap = Math.max(this.pbCap << 1, nb + 1024);
                    this.PB_OP = growU8(this.PB_OP, this.pbCap);
                    this.PB_ARG = growI32(this.PB_ARG, this.pbCap);
                    this.PB_TK = growI32(this.PB_TK, this.pbCap);
                }
                this.PB_OP[nb] = op;
                this.PB_ARG[nb] = arg;
                this.PB_TK[nb] = tk;
            } else {
                if (nb >= this.ebCap) {
                    this.ebCap = Math.max(this.ebCap << 1, nb + 1024);
                    this.EB_OP = growU8(this.EB_OP, this.ebCap);
                    this.EB_ARG = growI32(this.EB_ARG, this.ebCap);
                    this.EB_TK = growI32(this.EB_TK, this.ebCap);
                }
                this.EB_OP[nb] = op;
                this.EB_ARG[nb] = arg;
                this.EB_TK[nb] = tk;
            }
            return nb;
        };

        for (; i <= hi; i++) {
            const t = this.tokText(i);
            if (fn && (t === "#" || t === "%:") && i < hi && param.has(this.tokText(i + 1))) {
                const pidx = param.get(this.tokText(++i));
                emitOp(1, pidx, i - 1);
            } else if (fn && (t === "#" || t === "%:") && i < hi && this.tokText(i + 1) === "__VA_OPT__") {
                emitOp(5, 0, i);
            } else if ((t === "##" || t === "%:%:") && i > start && i < hi) {
                emitOp(2, 0, i);
            } else if (param.has(t)) {
                emitOp(3, param.get(t), i);
            } else if (va && t === "__VA_OPT__" && i < hi && this.tokText(i + 1) === "(") {
                const k = emitOp(4, 0, i);
                i++;
                let depth = 1;
                for (i++; i <= hi; i++) {
                    const vt = this.tokText(i);
                    if (vt === "(") depth++;
                    else if (vt === ")" && --depth === 0) break;
                    if ((vt === "#" || vt === "%:") && i < hi && param.has(this.tokText(i + 1))) {
                        emitOp(1, param.get(this.tokText(++i)), i - 1);
                    } else if ((vt === "##" || vt === "%:%:") && nb + 1 > k + 1) {
                        emitOp(2, 0, i);
                    } else if (param.has(vt)) {
                        emitOp(3, param.get(vt), i);
                    } else {
                        emitOp(0, 0, i);
                    }
                }
                if (perm) this.PB_ARG[k] = baseOff + nb + 1;
                else this.EB_ARG[k] = baseOff + nb + 1;
            } else {
                emitOp(0, 0, i);
            }
        }

        const bEnd = baseOff + nb + 1;
        if (perm) this.NBP = nb;
        else this.NB = nb;

        const m = { name, fn, np, va, b: bStart, e: bEnd };
        this.MAC.set(name, m);
        return m;
    }

    bOp(i)  { return i >= PERM_OFF ? this.PB_OP[i - PERM_OFF] : this.EB_OP[i]; }
    bArg(i) { return i >= PERM_OFF ? this.PB_ARG[i - PERM_OFF] : this.EB_ARG[i]; }
    bTk(i)  { return i >= PERM_OFF ? this.PB_TK[i - PERM_OFF] : this.EB_TK[i]; }

    ppNextTok() {
        if (this.SP > this.FL) return this.ST[this.SP--];
        if (!this.SRCOK) return 0;
        while (this.CP > this.CE) {
            if (++this.CL > this.NL[this.CF]) return 0;
            const t = this.LLO[this.CF][this.CL];
            const tt = this.tokText(t);
            if (tt === "#" || tt === "%:") {
                this.ppDirective(t, this.LHI[this.CF][this.CL]);
                continue;
            }
            if (!this.ON) continue;
            this.CP = t;
            this.CE = this.LHI[this.CF][this.CL];
        }
        return this.CP++;
    }

    ppPeek() {
        if (this.SP > this.FL) return this.ST[this.SP];
        if (!this.SRCOK) return 0;
        if (this.CP <= this.CE) return this.CP;
        const cf = this.CF;
        const nl = this.NL[cf];
        const llo = this.LLO[cf];
        for (let j = this.CL + 1; j <= nl; j++) {
            const t = llo[j];
            const tt = this.tokText(t);
            if (tt === "#" || tt === "%:") return 0;
            return t;
        }
        return 0;
    }

    ppRun(res, toOut) {
        while (true) {
            let t;
            if (this.SP > this.FL) t = this.ST[this.SP--];
            else if (this.SRCOK && this.CP <= this.CE) t = this.CP++;
            else break;

            if (this.tokKind(t) !== 1) {
                if (toOut) this.pushOut(t); else res.push(t);
                continue;
            }
            const name = this.tokText(t);
            if (this.INCOND && (name === "defined" || (HASOP.has(name) && this.tokText(this.ppPeek()) === "("))) {
                this.ppCondOp(name, t, res);
                continue;
            }
            const m = this.MAC.get(name);
            if (m === undefined) {
                if (name === "__LINE__") {
                    const te = this.tokEnd(t);
                    const tl = this.tokLine(t);
                    t = this.ppNewTok(String((te || tl) + this.LINEADJ), 2, this.tokSp(t), tl, this.tokFid(t), 0, this.tokMac(t));
                } else if (name === "__FILE__") {
                    t = this.ppNewTok('"' + this.FNAME[this.tokFid(t)] + '"', 3, this.tokSp(t), this.tokLine(t), this.tokFid(t), 0, this.tokMac(t));
                } else if (name === "__COUNTER__") {
                    t = this.ppNewTok(String(this.COUNTER++), 2, this.tokSp(t), this.tokLine(t), this.tokFid(t), 0, this.tokMac(t));
                } else if (name === "_Pragma" && this.tokText(this.ppPeek()) === "(") {
                    for (let x = this.ppNextTok(); x && this.tokText(x) !== ")"; x = this.ppNextTok());
                    continue;
                }
                if (toOut) this.pushOut(t); else res.push(t);
                continue;
            }
            const h = this.tokHs(t);
            if (h && this.HSS[h].indexOf("|" + name + "|") >= 0) {
                if (toOut) this.pushOut(t); else res.push(t);
                continue;
            }
            if (!m.fn) {
                this.ppSubstitute(m, t, this.ppHsAdd(h, name), null, null, null, 0);
            } else if (this.tokText(this.ppPeek()) !== "(") {
                if (toOut) this.pushOut(t); else res.push(t);
            } else {
                this.ppInvoke(m, t);
            }
        }
    }

    ppInvoke(m, t) {
        this.ppNextTok(); // consume '('
        const np = m.np;
        const va = m.va;
        let depth = 0;
        let na = 1;
        const lo = [0, 1];
        const hi = [0];
        const a = [0];
        let n = 0;
        let x;
        while (true) {
            x = this.ppNextTok();
            if (!x) {
                this.ppDiag(t, "unterminated invocation of " + m.name);
                return;
            }
            if (this.tokKind(x) === 5) {
                const xt = this.tokText(x);
                if (xt === "(") depth++;
                else if (xt === ")") {
                    if (!depth) break;
                    depth--;
                } else if (xt === "," && !depth && !(va && na >= np)) {
                    hi[na] = n;
                    lo[++na] = n + 1;
                    continue;
                }
            }
            a[++n] = x;
        }
        hi[na] = n;
        if (na === 1 && np === 0 && n === 0) na = 0;
        if (na < np) {
            if (!(va && na === np - 1)) this.ppDiag(t, "too few arguments for " + m.name);
            while (na < np) { lo[++na] = n + 1; hi[na] = n; }
        } else if (na > np) {
            this.ppDiag(t, "too many arguments for " + m.name);
        }
        const rh = this.ppHsAdd(this.ppHsInter(this.tokHs(t), this.tokHs(x)), m.name);
        const end = this.tokEnd(x) || this.tokLine(x);
        this.ppSubstitute(m, t, rh, a, lo, hi, end);
    }

    ppSubstitute(m, t, hs, a, lo, hi, end) {
        if (!end) end = this.tokEnd(t) || this.tokLine(t);
        const res = [];
        const xp = [];
        const done = [];
        this.ppBody(m.b, m.e, m, t, a, lo, hi, xp, done, res);
        const tmac = this.tokMac(t);
        const mac = tmac !== "" ? tmac : m.name;
        const line = this.tokLine(t);
        const fid = this.tokFid(t);
        let k = 0;
        for (let i = 0; i < res.length; i++) {
            const x = res[i];
            if (this.E_TK[x] === 8) continue;
            const h = this.E_TH[x];
            this.E_TH[x] = h ? this.ppHsUnion(h, hs) : hs;
            this.E_TL[x] = line;
            this.E_TF[x] = fid;
            this.E_TM[x] = mac;
            if (end !== line) this.E_TE[x] = end;
            res[k++] = x;
        }
        if (k > 0) this.E_TS[res[0]] = this.tokSp(t);
        for (let i = k - 1; i >= 0; i--) this.pushST(res[i]);
    }

    ppExpandArg(p, a, lo, hi, xp, done) {
        if (done[p]) return;
        done[p] = 1;
        const out = [];
        xp[p] = out;
        if (hi[p] < lo[p]) return;
        const fl = this.FL;
        const ok = this.SRCOK;
        this.FL = this.SP;
        this.SRCOK = 0;
        for (let i = hi[p]; i >= lo[p]; i--) this.pushST(this.ppCopy(a[i]));
        this.ppRun(out, false);
        this.FL = fl;
        this.SRCOK = ok;
    }

    ppStringize(p, a, lo, hi, t) {
        let s = "";
        for (let i = lo[p]; i <= hi[p]; i++) {
            const x = a[i];
            let v = this.tokText(x);
            const k = this.tokKind(x);
            if (k === 3 || k === 4) v = v.replace(/\\/g, "\\\\").replace(/"/g, '\\"');
            if (i > lo[p] && (this.tokSp(x) || this.tokLine(x) !== this.tokLine(a[i - 1]))) s += " ";
            s += v;
        }
        return this.ppNewTok('"' + s + '"', 3, this.tokSp(t), this.tokLine(t), this.tokFid(t), 0, "");
    }

    ppClassify(s) {
        if (!s) return 5;
        const c0 = s.charCodeAt(0);
        if (c0 === 34) return 3;
        if (c0 === 39) return 4;
        if ((c0 === 117 || c0 === 85 || c0 === 76) && s.length > 1) {
            const c1 = s.charCodeAt(1);
            if (c1 === 34) return 3;
            if (c1 === 39) return 4;
            if (c0 === 117 && c1 === 56 && s.length > 2) {
                const c2 = s.charCodeAt(2);
                if (c2 === 34) return 3;
                if (c2 === 39) return 4;
            }
        }
        if (c0 >= 128 || CHAR_CLS[c0] === 1) {
            let ok = true;
            for (let i = 1; i < s.length; i++) {
                const ch = s.charCodeAt(i);
                if (ch < 128 && !IS_ID_CONT[ch]) { ok = false; break; }
            }
            if (ok) return 1;
        }
        if ((c0 >= 48 && c0 <= 57) || (c0 === 46 && s.length > 1 && s.charCodeAt(1) >= 48 && s.charCodeAt(1) <= 57)) {
            let j = c0 === 46 ? 2 : 1;
            while (j < s.length) {
                const ch = s.charCodeAt(j);
                if ((ch === 101 || ch === 69 || ch === 112 || ch === 80) && j + 1 < s.length) {
                    const nch = s.charCodeAt(j + 1);
                    if (nch === 43 || nch === 45) { j += 2; continue; }
                }
                if (ch === 39 && j + 1 < s.length && s.charCodeAt(j + 1) < 128 && IS_ALNUM_US[s.charCodeAt(j + 1)]) { j += 2; continue; }
                if ((ch < 128 && IS_ALNUM_US[ch]) || ch === 46) { j++; continue; }
                break;
            }
            if (j === s.length) return 2;
        }
        return 5;
    }

    ppPaste(res, r, t) {
        const nr = r.length;
        if (!nr) return;
        const n = res.length;
        if (!n) {
            for (let i = 0; i < nr; i++) res.push(r[i]);
            return;
        }
        const x = res[n - 1];
        if (this.E_TK[x] === 8) {
            res[n - 1] = r[0];
        } else if (this.E_TK[r[0]] !== 8) {
            const s = this.E_TT[x] + this.E_TT[r[0]];
            const cls = this.ppClassify(s);
            if (cls === 5 && !VALID_PASTE_PUNCT.has(s)) {
                this.ppDiag(t, "pasting forms invalid token " + s);
                res.push(r[0]);
            } else {
                res[n - 1] = this.ppNewTok(s, cls, this.E_TS[x], this.E_TL[x], this.E_TF[x], this.ppHsInter(this.E_TH[x], this.E_TH[r[0]]), this.E_TM[x]);
            }
        }
        for (let i = 1; i < nr; i++) res.push(r[i]);
    }

    ppOperand(i, end, m, t, a, lo, hi, xp, done, r) {
        const op = this.bOp(i);
        if (op === 1) {
            r.push(this.ppStringize(this.bArg(i), a, lo, hi, t));
            return i + 1;
        }
        if (op === 3) {
            const p = this.bArg(i);
            for (let k = lo[p]; k <= hi[p]; k++) r.push(this.ppCopy(a[k]));
            if (r.length > 0) this.E_TS[r[0]] = this.tokSp(this.bTk(i));
            else r.push(this.ppNewTok("", 8, 0, this.tokLine(t), this.tokFid(t), 0, ""));
            return i + 1;
        }
        if (op === 4) {
            const nextI = this.ppVaOpt(i, m, t, a, lo, hi, xp, done, r);
            if (r.length === 0) r.push(this.ppNewTok("", 8, 0, this.tokLine(t), this.tokFid(t), 0, ""));
            return nextI;
        }
        if (op === 5) {
            const sub = [];
            const nextI = this.ppVaOpt(i + 1, m, t, a, lo, hi, xp, done, sub);
            let s = "";
            let first = true;
            for (let j = 0; j < sub.length; j++) {
                const st = sub[j];
                if (this.E_TK[st] === 8) continue;
                let v = this.E_TT[st];
                if (this.E_TK[st] === 3 || this.E_TK[st] === 4) v = v.replace(/\\/g, "\\\\").replace(/"/g, '\\"');
                if (!first && this.E_TS[st]) s += " ";
                s += v;
                first = false;
            }
            r.push(this.ppNewTok('"' + s + '"', 3, this.tokSp(this.bTk(i)), this.tokLine(t), this.tokFid(t), 0, ""));
            return nextI;
        }
        r.push(this.ppCopy(this.bTk(i)));
        return i + 1;
    }

    ppVaOpt(i, m, t, a, lo, hi, xp, done, r) {
        const end = this.bArg(i);
        const p = m.np;
        if (p) {
            this.ppExpandArg(p, a, lo, hi, xp, done);
            if (xp[p].length > 0) this.ppBody(i + 1, end, m, t, a, lo, hi, xp, done, r);
        }
        return end;
    }

    ppBody(i, end, m, t, a, lo, hi, xp, done, res) {
        while (i < end) {
            const op = this.bOp(i);
            if (op === 0) {
                res.push(this.ppCopy(this.bTk(i)));
                i++;
                continue;
            }
            if (op === 2) {
                const rop = this.bOp(i + 1);
                if (rop === 3 && m.va && this.bArg(i + 1) === m.np && res.length > 0 && this.E_TT[res[res.length - 1]] === ",") {
                    const p = this.bArg(i + 1);
                    if (hi[p] < lo[p]) res.pop();
                    else for (let k = lo[p]; k <= hi[p]; k++) res.push(this.ppCopy(a[k]));
                    i += 2;
                    continue;
                }
                const r = [];
                i = this.ppOperand(i + 1, end, m, t, a, lo, hi, xp, done, r);
                this.ppPaste(res, r, t);
                continue;
            }
            const nextI = op === 4 ? this.bArg(i) : i + 1;
            if (nextI < end && this.bOp(nextI) === 2) {
                const r = [];
                i = this.ppOperand(i, end, m, t, a, lo, hi, xp, done, r);
                for (let j = 0; j < r.length; j++) res.push(r[j]);
                continue;
            }
            if (op === 3) {
                const p = this.bArg(i);
                this.ppExpandArg(p, a, lo, hi, xp, done);
                const xpp = xp[p];
                for (let k = 0; k < xpp.length; k++) {
                    const j = this.ppCopy(xpp[k]);
                    if (k === 0) this.E_TS[j] = this.tokSp(this.bTk(i));
                    res.push(j);
                }
                i++;
                continue;
            }
            const r = [];
            i = this.ppOperand(i, end, m, t, a, lo, hi, xp, done, r);
            for (let j = 0; j < r.length; j++) res.push(r[j]);
        }
    }

    ppHeaderName(i, hi) {
        if (i > hi) return "";
        if (this.tokKind(i) === 3) return this.tokText(i);
        if (this.tokText(i) !== "<") return "";
        let s = "<";
        for (let k = i + 1; k <= hi; k++) {
            const tt = this.tokText(k);
            s += tt;
            if (tt === ">") return s;
        }
        return "";
    }

    ppExpandLine(lo, hi) {
        const fl = this.FL;
        const ok = this.SRCOK;
        this.FL = this.SP;
        this.SRCOK = 0;
        const res = [];
        for (let i = hi; i >= lo; i--) this.pushST(this.ppCopy(i));
        this.ppRun(res, false);
        this.FL = fl;
        this.SRCOK = ok;
        return res;
    }

    ppNorm(p) {
        if (p.indexOf("./") < 0 && p.indexOf("//") < 0) return p;
        const lead = p.charCodeAt(0) === 47 ? "/" : "";
        const a = p.split("/");
        const o = [];
        for (let i = 0; i < a.length; i++) {
            const s = a[i];
            if (s === "" || s === ".") continue;
            if (s === ".." && o.length > 0 && o[o.length - 1] !== "..") { o.pop(); continue; }
            o.push(s);
        }
        return lead + o.join("/");
    }

    ppExists(p) {
        let ex = this.EX.get(p);
        if (ex === undefined) {
            try { ex = file.stat(p).isFile; } catch { ex = false; }
            this.EX.set(p, ex);
        }
        return ex;
    }

    ppSearch(name, from, nxt) {
        if (name === "") return "";
        const q = name.charCodeAt(0) === 34; // '"'
        const rel = name.slice(1, name.length - 1);
        if (rel.charCodeAt(0) === 47) return this.ppExists(rel) ? rel : "";
        if (q && !nxt) {
            const fn = this.FNAME[from];
            const sl = fn.lastIndexOf("/");
            const base = sl >= 0 ? fn.slice(0, sl) : ".";
            const p = this.ppNorm(base + "/" + rel);
            if (this.ppExists(p)) return p;
        }
        let start = 0;
        if (nxt) {
            const fn = this.FNAME[from];
            for (let i = 0; i < this.incDir.length; i++) {
                if (fn.startsWith(this.incDir[i] + "/")) start = i + 1;
            }
        }
        for (let i = start; i < this.incDir.length; i++) {
            const p = this.ppNorm(this.incDir[i] + "/" + rel);
            if (this.ppExists(p)) return p;
        }
        return "";
    }

    ppResolve(name, from, nxt) {
        const k = name + "\0" + from + "\0" + (nxt ? "1" : "0");
        let r = this.RES.get(k);
        if (r === undefined) {
            r = this.ppSearch(name, from, nxt);
            this.RES.set(k, r);
        }
        return r;
    }

    ppRelease(fid) {
        if (this.FID.get(this.FNAME[fid]) === fid) return;
        this.LLO[fid] = null;
        this.LHI[fid] = null;
        this.DLINE[fid] = null;
        this.DIDX[fid] = null;
        this.NL[fid] = 0;
        this.DN[fid] = 0;
    }

    ppLoadText(path, text, perm, compact) {
        const fid = ++this.NF;
        this.FNAME[fid] = path;
        if (perm && compact) {
            const savedNP = this.NP;
            const { lo, hi, nl } = this.lexText(text, fid, false);
            this.NL[fid] = nl;
            this.LLO[fid] = lo;
            this.LHI[fid] = hi;
            this.ppGuard(fid);
            this.ccScanTypedefs(fid);

            // Copy only directive lines into permanent token arena
            const clo = [0];
            const chi = [0];
            let cnl = 0;
            let pid = this.NH;
            const E_TT = this.E_TT;
            const E_TK = this.E_TK;
            const E_TS = this.E_TS;
            const E_TL = this.E_TL;
            const E_TF = this.E_TF;
            for (let i = 1; i <= nl; i++) {
                const a = lo[i];
                const tt = E_TT[a];
                if (tt !== "#" && tt !== "%:") continue;
                const b = hi[i];
                const cnt = b - a + 1;
                if (pid + cnt >= this.pCap) this.ensurePerm(pid + cnt);
                const P_TT = this.P_TT;
                const P_TK = this.P_TK;
                const P_TS = this.P_TS;
                const P_TL = this.P_TL;
                const P_TF = this.P_TF;
                clo.push(PERM_OFF + pid + 1);
                for (let k = a; k <= b; k++) {
                    pid++;
                    P_TT[pid] = E_TT[k];
                    P_TK[pid] = E_TK[k];
                    P_TS[pid] = E_TS[k];
                    P_TL[pid] = E_TL[k];
                    P_TF[pid] = E_TF[k];
                }
                chi.push(PERM_OFF + pid);
                cnl++;
            }
            this.NH = pid;
            this.NP = savedNP;
            if (this.E_TT.length > 32768 && savedNP < 32768) {
                this.E_TT.length = savedNP + 1;
                this.E_TM.length = savedNP + 1;
            }
            this.NL[fid] = cnl;
            this.LLO[fid] = Int32Array.from(clo);
            this.LHI[fid] = Int32Array.from(chi);
            this.ppIndex(fid);
            this.FID.set(path, fid);
            this.FCOMPACT.add(fid);
            return fid;
        }
        const { lo, hi, nl } = this.lexText(text, fid, perm);
        this.NL[fid] = nl;
        this.LLO[fid] = lo;
        this.LHI[fid] = hi;
        this.ppIndex(fid);
        if (perm) {
            this.FID.set(path, fid);
            this.ppGuard(fid);
            this.ccScanTypedefs(fid);
        }
        return fid;
    }

    ppLoad(path, perm, compact) {
        const cached = this.FID.get(path);
        if (cached !== undefined) {
            if (!this.FCOMPACT.has(cached) || compact) return cached;
            let text;
            try { text = file.readFile(path); } catch { return 0; }
            return this.ppLoadText(path, text, false, false);
        }
        let text;
        try { text = file.readFile(path); } catch { return 0; }
        return this.ppLoadText(path, text, perm, compact);
    }

    ppIndex(fid) {
        const n = this.NL[fid];
        const llo = this.LLO[fid];
        const lhi = this.LHI[fid];
        const dline = [0];
        const didx = new Map();
        const st = [];
        let d = 0;
        const isPerm = n > 0 && llo[1] >= PERM_OFF;
        const TT = isPerm ? this.P_TT : this.E_TT;
        const off = isPerm ? PERM_OFF : 0;
        for (let i = 1; i <= n; i++) {
            const t = llo[i];
            const tt = TT[t - off];
            if (tt !== "#" && tt !== "%:") continue;
            dline.push(i);
            d++;
            didx.set(i, d);
            this.JMP.delete(t);
            if (t === lhi[i]) continue;
            const w = TT[t + 1 - off];
            if (w === "if" || w === "ifdef" || w === "ifndef") st.push(t);
            else if (st.length > 0 && (w === "elif" || w === "else" || w === "elifdef" || w === "elifndef")) {
                this.JMP.set(st[st.length - 1], i);
                st[st.length - 1] = t;
            } else if (st.length > 0 && w === "endif") {
                this.JMP.set(st.pop(), i);
            }
        }
        this.DLINE[fid] = Int32Array.from(dline);
        this.DIDX[fid] = didx;
        this.DN[fid] = d;
    }

    ppGuard(fid) {
        const n = this.NL[fid];
        if (n < 3) return;
        const llo = this.LLO[fid];
        const lhi = this.LHI[fid];
        const a = llo[1], b = llo[2], z = llo[n];
        if (!(this.tokText(a) === "#" && this.tokText(a + 1) === "ifndef" &&
              this.tokText(b) === "#" && this.tokText(b + 1) === "define" &&
              this.tokText(b + 2) === this.tokText(a + 2) &&
              this.tokText(z) === "#" && this.tokText(z + 1) === "endif")) return;
        let d = 1;
        for (let i = 2; i < n; i++) {
            const t = llo[i];
            if (this.tokText(t) !== "#" || t === lhi[i]) continue;
            const w = this.tokText(t + 1);
            if (w === "if" || w === "ifdef" || w === "ifndef") d++;
            else if (w === "endif") { if (--d === 0) return; }
            else if (d === 1 && (w === "else" || w === "elif" || w === "elifdef" || w === "elifndef")) return;
        }
        if (d === 1) this.GUARD.set(fid, this.tokText(a + 2));
    }

    ppProcess(fid, emit) {
        const sf = this.CF, sl = this.CL, sp = this.CP, se = this.CE, se2 = this.EMIT;
        this.CF = fid;
        this.EMIT = emit ? 1 : 0;
        const ifd = this.IFD;
        const on = this.ON;
        const llo = this.LLO[fid];
        const lhi = this.LHI[fid];

        if (emit) {
            const last = this.NL[fid];
            const isPerm = last > 0 && llo[1] >= PERM_OFF;
            const ttArr = isPerm ? this.P_TT : this.E_TT;
            const tkArr = isPerm ? this.P_TK : this.E_TK;
            const off = isPerm ? PERM_OFF : 0;
            const MAC = this.MAC;
            let OUT = this.OUT;
            let outCap = OUT.length;
            let nout = this.NOUT;

            for (this.CL = 1; this.CL <= last; this.CL++) {
                const t = llo[this.CL];
                const e = lhi[this.CL];
                const firstTxt = ttArr[t - off];
                if (firstTxt === "#" || firstTxt === "%:") {
                    this.NOUT = nout;
                    this.CP = 1; this.CE = 0;
                    this.ppDirective(t, e);
                    OUT = this.OUT; outCap = OUT.length; nout = this.NOUT;
                    if (!this.ON) {
                        const jmp = this.JMP.get(t);
                        if (jmp !== undefined) this.CL = jmp - 1;
                    }
                    continue;
                }
                if (!this.ON) continue;
                let p = t;
                for (; p <= e; p++) {
                    const idx = p - off;
                    if (tkArr[idx] === 1) {
                        const w = ttArr[idx];
                        if (MAC.has(w) || (w.charCodeAt(0) === 95 && DYNAMIC.has(w))) break;
                    }
                    if (++nout >= outCap) {
                        OUT = growI32(OUT, nout + 1024);
                        this.OUT = OUT;
                        outCap = OUT.length;
                    }
                    OUT[nout] = p;
                }
                if (p > e) continue;
                this.NOUT = nout;
                this.CP = p;
                this.CE = e;
                this.ppRun(null, true);
                OUT = this.OUT; outCap = OUT.length; nout = this.NOUT;
                this.CP = 1;
                this.CE = 0;
            }
            this.NOUT = nout;
        } else {
            const last = this.DN[fid];
            const dline = this.DLINE[fid];
            const didx = this.DIDX[fid];
            for (let d = 1; d <= last; d++) {
                this.CL = dline[d];
                const t = llo[this.CL];
                this.CP = 1; this.CE = 0;
                this.ppDirective(t, lhi[this.CL]);
                if (!this.ON) {
                    const jmp = this.JMP.get(t);
                    if (jmp !== undefined) d = didx.get(jmp) - 1;
                }
            }
        }
        if (this.IFD !== ifd) {
            this.ppDiag(llo[this.NL[fid]], "unterminated conditional");
            this.IFD = ifd;
            this.ON = on;
        }
        this.CF = sf; this.CL = sl; this.CP = sp; this.CE = se; this.EMIT = se2;
    }

    ppDepth() {
        for (let i = this.BRSEEN + 1; i <= this.NOUT; i++) {
            const t = this.tokText(this.OUT[i]);
            if (t === "{") this.BRDEPTH++;
            else if (t === "}") this.BRDEPTH--;
        }
        this.BRSEEN = this.NOUT;
        return this.BRDEPTH;
    }

    ppInclude(i, hi, nxt, t) {
        if (this.INCFATAL) return;
        let name = this.ppHeaderName(i, hi);
        if (name === "") {
            const r = this.ppExpandLine(i, hi);
            name = "";
            if (r.length > 0 && this.tokKind(r[0]) === 3) name = this.tokText(r[0]);
            else if (r.length > 0 && this.tokText(r[0]) === "<") {
                for (let k = 0; k < r.length; k++) name += this.tokText(r[k]);
            }
        }
        const path = this.ppResolve(name, this.tokFid(t), nxt);
        if (path === "") { this.nmiss++; return; }
        if (this.ONCE.has(path)) return;
        let emit = this.tuMode || RE_FRAG_INC.test(path) ||
            (this.EMIT && (this.ppDepth() > 0 || (this.NOUT > 0 && MIDDLE.has(this.tokText(this.OUT[this.NOUT])))));
        if (this.mode === "events" && RE_INC_CH.test(path)) emit = false;
        const fid = this.ppLoad(path, true, !emit);
        if (!fid) return;
        const guard = this.GUARD.get(fid);
        if (guard !== undefined && this.MAC.has(guard)) {
            this.ppRelease(fid);
            return;
        }
        if (++this.INCDEPTH > 200) {
            this.ppDiag(t, "include nested too deeply");
            this.INCDEPTH--;
            this.INCFATAL = 1;
            this.ppRelease(fid);
            return;
        }
        this.ppProcess(fid, emit);
        this.ppRelease(fid);
        this.INCDEPTH--;
    }

    ppEmbed(i, hi, t) {
        const name = this.ppHeaderName(i, hi);
        if (name === "") { this.ppDiag(t, "bad #embed"); return; }
        if (name.charCodeAt(0) === 34) i += 1;
        else if (name.charCodeAt(0) === 60) {
            while (i <= hi && this.tokText(i) !== ">") i++;
            i++;
        }
        let lim = -1;
        const pre = [], suf = [], empty = [];
        while (i <= hi) {
            const key = this.tokText(i).replace(/^__|__$/g, "");
            i++;
            if (i > hi || this.tokText(i) !== "(") continue;
            let d = 1;
            let j = i + 1;
            for (i++; i <= hi; i++) {
                const tt = this.tokText(i);
                if (tt === "(") d++;
                else if (tt === ")" && --d === 0) break;
            }
            if (key === "limit") {
                const r = this.ppExpandLine(j, i - 1);
                lim = r.length > 0 ? Number(this.ppIfValue(r).v) : 0;
            } else if (key === "prefix") { for (; j < i; j++) pre.push(j); }
            else if (key === "suffix") { for (; j < i; j++) suf.push(j); }
            else if (key === "if_empty") { for (; j < i; j++) empty.push(j); }
            i++;
        }
        const path = this.ppResolve(name, this.tokFid(t), false);
        if (path === "") { this.ppDiag(t, "#embed file not found " + name); return; }
        if (!this.EMIT) return;
        let bytes;
        try { bytes = file.readBytes(path); } catch { return; }
        let n = bytes.length;
        if (lim >= 0 && lim < n) n = lim;
        if (!n) {
            for (let k = 0; k < empty.length; k++) this.pushOut(this.ppCopy(empty[k]));
            return;
        }
        const tl = this.tokLine(t), tf = this.tokFid(t);
        for (let k = 0; k < pre.length; k++) this.pushOut(this.ppCopy(pre[k]));
        for (let k = 0; k < n; k++) {
            if (k > 0) this.pushOut(this.ppNewTok(",", 5, 0, tl, tf, 0, ""));
            this.pushOut(this.ppNewTok(String(bytes[k]), 2, 0, tl, tf, 0, ""));
        }
        for (let k = 0; k < suf.length; k++) this.pushOut(this.ppCopy(suf[k]));
    }

    ppHas(name, t) {
        this.ppNextTok(); // '('
        let d = 1;
        let key = "";
        let first = "";
        let x;
        while ((x = this.ppNextTok())) {
            const xt = this.tokText(x);
            if (xt === "(") d++;
            else if (xt === ")" && --d === 0) break;
            if (first === "") first = xt;
            key += xt;
        }
        if (name === "__has_include" || name === "__has_include_next" || name === "__has_embed") {
            const s = first.charCodeAt(0) === 34 ? first : key.slice(0, key.indexOf(">") + 1);
            return this.ppResolve(s, this.tokFid(t), name === "__has_include_next") !== "" ? 1 : 0;
        }
        const hk = name + " " + key;
        return this.HAS.has(hk) ? Number(this.HAS.get(hk)) : 0;
    }

    ppCondOp(name, t, res) {
        let v;
        if (name === "defined") {
            let x = this.ppNextTok();
            const paren = this.tokText(x) === "(";
            if (paren) x = this.ppNextTok();
            const xt = this.tokText(x);
            v = (this.MAC.has(xt) || HASOP.has(xt) || DYNAMIC.has(xt)) ? 1 : 0;
            if (paren) this.ppNextTok();
        } else {
            v = this.ppHas(name, t);
        }
        res.push(this.ppNewTok(String(v), 2, 1, this.tokLine(t), this.tokFid(t), 0, ""));
    }

    ppCondition(lo, hi) {
        if (lo > hi) { this.ppDiag(lo - 2, "#if with no expression"); return 0; }
        const fl = this.FL;
        const ok = this.SRCOK;
        this.FL = this.SP;
        this.SRCOK = 0;
        for (let i = hi; i >= lo; i--) this.pushST(this.ppCopy(i));
        const r = [];
        this.INCOND = 1;
        this.ppRun(r, false);
        this.INCOND = 0;
        this.FL = fl;
        this.SRCOK = ok;
        return this.ppIfValue(r).v !== 0n ? 1 : 0;
    }

    ppIfValue(r) {
        this.IP = 0;
        this.IN = r.length;
        return this.ppTernary(r, true);
    }

    ppTernary(r, live) {
        const c = this.ppBinary(r, 1, live);
        if (this.IP < this.IN && this.tokText(r[this.IP]) === "?") {
            this.IP++;
            const a = this.ppTernary(r, live && c.v !== 0n);
            if (this.IP < this.IN && this.tokText(r[this.IP]) === ":") this.IP++;
            const b = this.ppTernary(r, live && c.v === 0n);
            return { u: a.u || b.u, v: c.v === 0n ? b.v : a.v };
        }
        return c;
    }

    ppBinary(r, minp, live) {
        let a = this.ppUnary(r, live);
        while (this.IP < this.IN) {
            const op = this.tokText(r[this.IP]);
            const p = BINPREC.get(op);
            if (p === undefined || p < minp) break;
            this.IP++;
            if (op === "&&") {
                const b = this.ppBinary(r, p + 1, live && a.v !== 0n);
                a = numBool(a.v !== 0n && b.v !== 0n);
                continue;
            }
            if (op === "||") {
                const b = this.ppBinary(r, p + 1, live && a.v === 0n);
                a = numBool(a.v !== 0n || b.v !== 0n);
                continue;
            }
            const b = this.ppBinary(r, p + 1, live);
            if (op === "+") a = numAdd(a, b);
            else if (op === "-") a = numSub(a, b);
            else if (op === "*") a = numMul(a, b);
            else if (op === "/" || op === "%") {
                if (b.v === 0n) {
                    if (live && r.length > 0) this.ppDiag(r[0], "division by zero in #if");
                    a = numBool(false);
                } else {
                    a = numDivMod(a, b, op === "%");
                }
            } else if (op === "<<" || op === ">>") a = numShift(a, b, op === "<<");
            else if (op === "<") a = numBool(numCmp(a, b) < 0);
            else if (op === ">") a = numBool(numCmp(a, b) > 0);
            else if (op === "<=") a = numBool(numCmp(a, b) <= 0);
            else if (op === ">=") a = numBool(numCmp(a, b) >= 0);
            else if (op === "==") a = numBool(a.v === b.v);
            else if (op === "!=") a = numBool(a.v !== b.v);
            else a = numBits(a, b, op);
        }
        return a;
    }

    ppUnary(r, live) {
        if (this.IP >= this.IN) {
            if (r.length > 0) this.ppDiag(r[0], "bad #if expression");
            return { u: false, v: 0n };
        }
        const tok = r[this.IP++];
        const t = this.tokText(tok);
        const k = this.tokKind(tok);
        if (k === 2) return numParse(t);
        if (k === 1) return t === "true" ? { u: false, v: 1n } : { u: false, v: 0n };
        if (k === 4) {
            const q1 = t.indexOf("'");
            const s = t.slice(q1 + 1, t.length - 1);
            return ppCharValue(s, t.charCodeAt(0) === 39);
        }
        if (t === "(") {
            const v = this.ppTernary(r, live);
            if (this.IP < this.IN && this.tokText(r[this.IP]) === ")") this.IP++;
            return v;
        }
        if (t === "!") return numBool(this.ppUnary(r, live).v === 0n);
        if (t === "~") return numInv(this.ppUnary(r, live));
        if (t === "-") return numNeg(this.ppUnary(r, live));
        if (t === "+") return this.ppUnary(r, live);
        if (r.length > 0) this.ppDiag(r[0], "bad token in #if: " + t);
        return { u: false, v: 0n };
    }

    ppDirective(t, e) {
        if (t === e) return;
        let a = t + 1;
        const name = this.tokText(a++);
        if (name === "if" || name === "ifdef" || name === "ifndef") {
            const ifd = ++this.IFD;
            if (ifd >= this.IFP.length) {
                this.IFP = growU8(this.IFP, ifd + 64);
                this.IFT = growU8(this.IFT, ifd + 64);
            }
            this.IFP[ifd] = this.ON;
            let v;
            if (!this.ON) v = 0;
            else if (name === "if") v = this.ppCondition(a, e);
            else {
                const w = a <= e ? this.tokText(a) : "";
                v = ((this.MAC.has(w) || HASOP.has(w) || DYNAMIC.has(w)) === (name === "ifdef")) ? 1 : 0;
            }
            if (this.ON && this.EMIT) this.ppCondRow(t, name, a, e);
            this.ON = (this.IFP[ifd] && v) ? 1 : 0;
            this.IFT[ifd] = v;
            return;
        }
        if (name === "elif" || name === "elifdef" || name === "elifndef" || name === "else") {
            if (!this.IFD) { this.ppDiag(t, "#" + name + " without #if"); return; }
            if (!this.IFP[this.IFD] || this.IFT[this.IFD]) { this.ON = 0; return; }
            this.ON = 1;
            let v;
            if (name === "else") v = 1;
            else if (name === "elif") v = this.ppCondition(a, e);
            else {
                const w = a <= e ? this.tokText(a) : "";
                v = (this.MAC.has(w) === (name === "elifdef")) ? 1 : 0;
            }
            this.ON = v;
            this.IFT[this.IFD] = v;
            return;
        }
        if (name === "endif") {
            if (!this.IFD) { this.ppDiag(t, "#endif without #if"); return; }
            this.ON = this.IFP[this.IFD--];
            return;
        }
        if (!this.ON) return;
        if (name === "define") {
            this.ppDefine(a, e);
            if (this.EMIT) this.ccMacroRow(a, e);
        } else if (name === "undef") {
            if (a <= e) this.MAC.delete(this.tokText(a));
        } else if (name === "include" || name === "include_next" || name === "import") {
            if (this.EMIT) this.ccIncludeRow(this.ppHeaderName(a, e), t);
            this.ppInclude(a, e, name === "include_next", t);
        } else if (name === "embed") {
            this.ppEmbed(a, e, t);
        } else if (name === "error" || name === "warning") {
            let s = "";
            for (let i = a; i <= e; i++) s += " " + this.tokText(i);
            this.ppDiag(t, "#" + name + s);
        } else if (name === "pragma") {
            if (a <= e && this.tokText(a) === "once") this.ONCE.add(this.FNAME[this.tokFid(t)]);
        } else if (name === "line") {
            const r = this.ppExpandLine(a, e);
            if (r.length > 0) this.LINEADJ = parseInt(this.tokText(r[0]), 10) - this.tokLine(t) - 1;
        } else if (name !== "ident" && name !== "sccs" && this.tokKind(t + 1) !== 2) {
            this.ppDiag(t, "unknown directive #" + name);
        }
    }

    ppCondRow(t, name, a, e) {
        let s = "";
        for (let i = a; i <= e && s.length < 160; i++) {
            s += (i > a && this.tokSp(i) ? " " : "") + this.tokText(i);
        }
        this.ROW.push("I\t" + name + "\t" + s + "\t" + this.FNAME[this.tokFid(t)] + "\t" + this.tokLine(t));
    }

    ccRow(kind, text) {
        this.ROW.push(kind + "\t" + text);
    }

    ccMacroRow(a, e) {
        const f = (a < e && this.tokText(a + 1) === "(" && !this.tokSp(a + 1)) ? 1 : 0;
        let s = "";
        if (this.mode === "events") {
            let i = a + 1;
            if (f) {
                let d = 0;
                for (; i <= e; i++) {
                    const tt = this.tokText(i);
                    if (tt === "(") d++;
                    else if (tt === ")" && --d === 0) { i++; break; }
                }
            }
            for (; i <= e && s.length < 4000; i++) {
                s += (s !== "" && this.tokSp(i) ? " " : "") + this.tokText(i);
            }
            if (s) s = s.replace(RE_CTRL_WS, " ");
        }
        this.ROW.push("M\t" + this.tokText(a) + "\t" + this.FNAME[this.tokFid(a)] + "\t" + this.tokLine(a) + "\t" + f + (this.mode === "events" ? "\t" + s : ""));
    }

    ccIncludeRow(name, t) {
        if (name !== "") this.ROW.push("N\t" + name + "\t" + this.FNAME[this.tokFid(t)] + "\t" + this.tokLine(t));
    }

    ccScanTypedefs(fid) {
        const n = this.NL[fid];
        if (!n) return;
        let i = this.LLO[fid][1];
        const e = this.LHI[fid][n];
        for (; i <= e; i++) {
            if (this.tokText(i) !== "typedef" || (i > this.LLO[fid][1] && this.tokText(i - 1) === "define")) continue;
            let d = 0;
            let found = 0;
            for (i++; i <= e; i++) {
                const t = this.tokText(i);
                if (t === "{" || t === "[" || t === "(") {
                    if (t === "(" && !d && i + 3 <= e && this.tokText(i + 1) === "*" && this.tokKind(i + 2) === 1 && this.tokText(i + 3) === ")") {
                        this.GT.add(this.tokText(i + 2));
                        found = 1;
                    }
                    if (t === "[" && !d && this.tokKind(i - 1) === 1 && !found) this.GT.add(this.tokText(i - 1));
                    if (t === "(" && !d && this.tokKind(i - 1) === 1 && !found && !KEYW.has(this.tokText(i - 1))) {
                        this.GT.add(this.tokText(i - 1));
                        found = 1;
                    }
                    d++;
                } else if (t === "}" || t === "]" || t === ")") {
                    d--;
                } else if (!d && (t === "," || t === ";")) {
                    if (!found && this.tokKind(i - 1) === 1) this.GT.add(this.tokText(i - 1));
                    if (t === ";") break;
                }
            }
        }
    }

    // ---- C Parser ----

    ccStart(n) {
        const ev = this.mode === "events";
        if (n + 8 >= this.PK.length) {
            const cap = Math.max(this.PK.length << 1, n + 1024);
            this.PK = new Uint8Array(cap);
            if (ev) this.MATCH = new Int32Array(cap);
        }
        const st = ev ? [] : null;
        const PT = this.PT;
        const PK = this.PK;
        const MATCH = this.MATCH;
        const OUT = this.OUT;
        const P_TT = this.P_TT, E_TT = this.E_TT;
        const P_TK = this.P_TK, E_TK = this.E_TK;
        if (ev) MATCH.fill(0, 0, n + 2);

        for (let i = 1; i <= n; i++) {
            const t = OUT[i];
            let s, k;
            if (t >= PERM_OFF) {
                const p = t - PERM_OFF;
                s = P_TT[p];
                k = P_TK[p];
            } else {
                s = E_TT[t];
                k = E_TK[t];
            }
            PT[i] = s;
            PK[i] = k;
            if (k === 5) {
                if (s.length === 1) {
                    if (ev) {
                        if (s === "(" || s === "[" || s === "{") st.push(i);
                        else if ((s === ")" || s === "]" || s === "}") && st.length > 0) MATCH[st.pop()] = i;
                    }
                } else if (s.length === 2) {
                    const ds = DIG.get(s);
                    if (ds !== undefined) {
                        PT[i] = ds;
                        if (ev) {
                            if (ds === "[" || ds === "{") st.push(i);
                            else if (st.length > 0) MATCH[st.pop()] = i;
                        }
                    }
                }
            }
        }
        for (let i = n + 1; i <= n + 4; i++) { PT[i] = ""; PK[i] = 0; }
        this.N = n;
        this.P = 1;
        this.NN = 0;
        this.TD.clear();
        this.VAR.clear();
        this.NU = 0;
        this.CURFN = "";
        this.NERR = 0;
    }

    ccNode(kind, at) {
        const n = ++this.NN;
        if (n >= this.nCap) {
            this.nCap = Math.max(this.nCap << 1, n + 1024);
            this.NBEG = growI32(this.NBEG, this.nCap);
            this.NC = growI32(this.NC, this.nCap);
            this.NZ = growI32(this.NZ, this.nCap);
            this.NX = growI32(this.NX, this.nCap);
        }
        this.NK[n] = kind;
        this.NBEG[n] = at;
        this.NC[n] = 0;
        this.NZ[n] = 0;
        this.NX[n] = 0;
        this.NV[n] = null;
        return n;
    }

    ccAdd(p, c) {
        if (!c) return;
        const z = this.NZ[p];
        if (z) this.NX[z] = c;
        else this.NC[p] = c;
        this.NZ[p] = c;
    }

    toSyntaxTree(root = 1) {
        if (!root || root > this.NN) return null;
        const NONE = 0xFFFFFFFF;
        const NC = this.NC, NX = this.NX, NK = this.NK, NBEG = this.NBEG;
        const nodes = [];
        const parents = [];
        const stk = [root];
        const pstk = [NONE];
        while (stk.length > 0) {
            const u = stk.pop();
            const pi = pstk.pop();
            const idx = nodes.length;
            nodes.push(u);
            parents.push(pi);
            let c = NC[u];
            if (c) {
                const kids = [];
                while (c) { kids.push(c); c = NX[c]; }
                for (let i = kids.length - 1; i >= 0; i--) {
                    stk.push(kids[i]);
                    pstk.push(idx);
                }
            }
        }
        const n = nodes.length;
        const parent = new Uint32Array(n);
        const kind = new Uint16Array(n);
        const value = new Uint32Array(n);
        const tok = new Uint32Array(n);
        const tokEnd = new Uint32Array(n);
        const kindMap = new Map();
        const kinds = [];
        for (let i = 0; i < n; i++) {
            const u = nodes[i];
            parent[i] = parents[i];
            value[i] = u;
            const b = NBEG[u] > 0 ? NBEG[u] : 0;
            tok[i] = b;
            tokEnd[i] = b;
            const kname = NK[u] || "";
            let ki = kindMap.get(kname);
            if (ki === undefined) { ki = kinds.length; kindMap.set(kname, ki); kinds.push(kname); }
            kind[i] = ki;
        }
        return SyntaxTree.fromParents({ columns: { parent, kind, value, tok, tokEnd }, kinds });
    }

    ccErr(msg) {
        this.NERR++;
        if (this.NERR <= 20) {
            const idx = this.P <= this.N ? this.P : this.N;
            if (idx >= 1) this.ppDiag(this.OUT[idx], "parse: " + msg + " near '" + this.PT[this.P] + "'");
        }
    }

    ccExpect(s) {
        if (this.PT[this.P] === s) { this.P++; return 1; }
        this.ccErr("expected '" + s + "'");
        return 0;
    }

    ccBalanced() {
        let d = 0;
        const PT = this.PT;
        for (; this.P <= this.N; this.P++) {
            const t = PT[this.P];
            if (t === "(" || t === "[" || t === "{") d++;
            else if (t === ")" || t === "]" || t === "}") {
                if (--d <= 0) { this.P++; return; }
            }
        }
    }

    ccRecover() {
        let d = 0;
        const PT = this.PT;
        for (; this.P <= this.N; this.P++) {
            const t = PT[this.P];
            if (t === "(" || t === "[" || t === "{") d++;
            else if (t === ")" || t === "]") d--;
            else if (t === "}") {
                if (d <= 0) return;
                if (--d === 0) { this.P++; return; }
            } else if (t === ";" && d <= 0) { this.P++; return; }
        }
    }

    ccAttrs() {
        const PT = this.PT;
        while (true) {
            const t = PT[this.P];
            if (t === "__attribute__" || t === "__declspec" || t === "__attribute" ||
                t === "_Alignas" || t === "alignas" || t === "__asm__" || t === "__asm" ||
                (t === "asm" && PT[this.P + 1] === "(")) {
                this.P++;
                if (PT[this.P] === "(") this.ccBalanced();
            } else if (t === "[" && PT[this.P + 1] === "[") {
                this.ccBalanced();
            } else return;
        }
    }

    ccIsTypeName(name) {
        if (this.TD.get(name)) return true;
        if (this.VAR.get(name)) return false;
        const len = name.length;
        return this.GT.has(name) || (len >= 2 && name.charCodeAt(len - 1) === 116 && name.charCodeAt(len - 2) === 95);
    }

    ccShadow(name, kind) {
        if (name === "") return;
        const nu = ++this.NU;
        if (nu >= this.UNDO_VAR.length) {
            this.UNDO_VAR = growU8(this.UNDO_VAR, nu + 256);
            this.UNDO_TD = growU8(this.UNDO_TD, nu + 256);
        }
        this.UNDO_NAME[nu] = name;
        this.UNDO_VAR[nu] = this.VAR.get(name) || 0;
        this.UNDO_TD[nu] = this.TD.get(name) || 0;
        if (kind) { this.VAR.set(name, kind); this.TD.set(name, 0); }
        else { this.TD.set(name, 1); this.VAR.set(name, 0); }
    }

    ccUnwind(mark) {
        while (this.NU > mark) {
            const nu = this.NU--;
            const name = this.UNDO_NAME[nu];
            this.VAR.set(name, this.UNDO_VAR[nu]);
            this.TD.set(name, this.UNDO_TD[nu]);
        }
    }

    ccTypeStart(i) {
        if (this.PK[i] !== 1) return false;
        const t = this.PT[i];
        return SPEC.has(t) || QUAL.has(t) || t === "struct" || t === "union" || t === "enum" ||
            t === "typeof" || t === "__typeof__" || t === "__typeof" || t === "typeof_unqual" ||
            t === "_Atomic" || t === "_BitInt" ||
            (t === "__extension__" && this.ccTypeStart(i + 1)) ||
            this.ccIsTypeName(t);
    }

    ccDeclStart() {
        const P = this.P;
        const PT = this.PT;
        const PK = this.PK;
        const t = PT[P];
        if (PK[P] !== 1) return t === "[" && PT[P + 1] === "[";
        if (SPEC.has(t) || QUAL.has(t) || STOR.has(t) || t === "struct" || t === "union" ||
            t === "enum" || t === "typeof" || t === "__typeof__" || t === "typeof_unqual" ||
            t === "__typeof" || t === "_Atomic" || t === "_Alignas" || t === "alignas" ||
            t === "_Static_assert" || t === "static_assert" || t === "__attribute__" || t === "_BitInt") {
            return t !== "__extension__" || this.ccTypeStart(P + 1) || STOR.has(PT[P + 1]);
        }
        if (KEYW.has(t)) return false;
        if (this.VAR.get(t)) return false;
        if (PK[P + 1] === 1 && !KEYW.has(PT[P + 1])) return true;
        if (this.ccIsTypeName(t)) {
            const n1 = PT[P + 1];
            return (n1 !== "(" && n1 !== "." && n1 !== "->" && n1 !== "[" && !ASSIGN.has(n1)) ||
                (n1 === "(" && PT[P + 2] === "*");
        }
        if (PT[P + 1] === "*") {
            let i = P + 1;
            while (PT[i] === "*" || QUAL.has(PT[i])) i++;
            const n = PT[i + 1];
            return PK[i] === 1 && (n === "=" || n === ";" || n === "," || n === "[");
        }
        return false;
    }

    ccSpecifiers(parent) {
        let seen = 0;
        let flags = "";
        let weak = 0;
        const PT = this.PT;
        const PK = this.PK;
        while (this.P <= this.N) {
            const t = PT[this.P];
            if (STOR.has(t)) {
                flags += " " + t;
                const n = this.ccNode("storage_class_specifier", this.P++);
                this.NV[n] = t;
                this.ccAdd(parent, n);
            } else if (QUAL.has(t)) {
                const n = this.ccNode("type_qualifier", this.P++);
                this.NV[n] = t;
                this.ccAdd(parent, n);
            } else if (t === "_Atomic") {
                this.P++;
                if (PT[this.P] === "(") {
                    this.P++;
                    this.ccAdd(parent, this.ccTypeName());
                    this.ccExpect(")");
                    seen = 1;
                }
            } else if (SPEC.has(t)) {
                const n = this.ccNode("primitive_type", this.P++);
                this.NV[n] = t;
                this.ccAdd(parent, n);
                seen = 1;
            } else if (t === "struct" || t === "union" || t === "enum") {
                this.ccAdd(parent, this.ccTag());
                seen = 1;
            } else if (t === "typeof" || t === "__typeof__" || t === "__typeof" || t === "typeof_unqual") {
                const n = this.ccNode("typeof_specifier", this.P++);
                if (this.ccExpect("(")) {
                    this.ccAdd(n, this.ccTypeStart(this.P) ? this.ccTypeName() : this.ccExpression());
                    this.ccExpect(")");
                }
                this.ccAdd(parent, n);
                seen = 1;
            } else if (t === "_BitInt") {
                this.P++;
                if (PT[this.P] === "(") this.ccBalanced();
                seen = 1;
            } else if (t === "__attribute__" || t === "__declspec" || t === "_Alignas" || t === "alignas" ||
                       (t === "[" && PT[this.P + 1] === "[") || t === "__asm__") {
                this.ccAttrs();
            } else if (!seen && PK[this.P] === 1 && !KEYW.has(t)) {
                const n1 = PT[this.P + 1];
                if (!(this.TYPECTX && n1 === ")") && !this.ccIsTypeName(t) &&
                    !(PK[this.P + 1] === 1 && !KEYW.has(n1)) && n1 !== "*" && !QUAL.has(n1) && n1 !== "__attribute__") {
                    break;
                }
                this.TYPECTX = 0;
                weak = this.ccIsTypeName(t) ? 0 : 1;
                const n = this.ccNode("type_identifier", this.P++);
                this.NV[n] = t;
                this.ccAdd(parent, n);
                seen = 1;
            } else if (weak && PK[this.P] === 1 && !KEYW.has(t) && PT[this.P + 1] === "*" && !this.VAR.get(t)) {
                const n = this.ccNode("type_identifier", this.P++);
                this.NV[n] = t;
                this.ccAdd(parent, n);
                weak = 0;
            } else if (seen && PK[this.P] === 1 && !KEYW.has(t) && PK[this.P + 1] === 1 && !KEYW.has(PT[this.P + 1])) {
                this.P++;
            } else break;
        }
        this.TYPECTX = 0;
        this.FLAGS = flags;
        return seen;
    }

    ccTag() {
        const PT = this.PT;
        const PK = this.PK;
        const kind = PT[this.P];
        const n = this.ccNode(kind + "_specifier", this.P++);
        if (ATTR.has(PT[this.P])) this.ccAttrs();
        let name = "";
        if (PK[this.P] === 1 && !KEYW.has(PT[this.P])) {
            name = PT[this.P];
            this.NV[n] = name;
            this.P++;
        }
        if (ATTR.has(PT[this.P])) this.ccAttrs();
        if (kind === "enum" && PT[this.P] === ":") { this.P++; this.ccSpecifiers(n); }
        if (PT[this.P] !== "{") return n;
        if (name !== "") {
            const o = this.OUT[this.NBEG[n]];
            this.ccRow("T", kind + "\t" + name + "\t" + this.FNAME[this.tokFid(o)] + "\t" + this.tokLine(o));
        }
        this.P++;
        let body;
        if (kind === "enum") {
            body = this.ccNode("enumerator_list", this.P - 1);
            while (this.P <= this.N && PT[this.P] !== "}") {
                if (PK[this.P] !== 1) { this.ccErr("expected enumerator"); this.ccRecover(); break; }
                const m = this.ccNode("enumerator", this.P);
                this.NV[m] = PT[this.P];
                this.ccShadow(PT[this.P], 2);
                this.P++;
                this.ccAttrs();
                if (PT[this.P] === "=") { this.P++; this.ccAdd(m, this.ccConditional()); }
                this.ccAdd(body, m);
                if (PT[this.P] !== ",") break;
                this.P++;
            }
        } else {
            body = this.ccNode("field_declaration_list", this.P - 1);
            while (this.P <= this.N && PT[this.P] !== "}") {
                if (PT[this.P] === ";") { this.P++; continue; }
                if (PT[this.P] === "_Static_assert" || PT[this.P] === "static_assert") {
                    this.ccAdd(body, this.ccStaticAssert());
                    continue;
                }
                const m = this.ccNode("field_declaration", this.P);
                const v = this.P;
                this.ccSpecifiers(m);
                while (this.P <= this.N && PT[this.P] !== ";" && PT[this.P] !== "}") {
                    if (PT[this.P] !== ":") this.ccAdd(m, this.ccDeclarator());
                    if (PT[this.P] === ":") { this.P++; this.ccAdd(m, this.ccConditional()); }
                    this.ccAttrs();
                    if (PT[this.P] !== ",") break;
                    this.P++;
                }
                if (PT[this.P] === ";") this.P++;
                else if (this.P === v) { this.ccErr("bad member"); this.ccRecover(); }
                else if (PT[this.P] !== "}") { this.ccErr("expected ';' after member"); this.ccRecover(); }
                this.ccAdd(body, m);
            }
        }
        this.ccExpect("}");
        this.ccAdd(n, body);
        if (ATTR.has(PT[this.P])) this.ccAttrs();
        return n;
    }

    ccDeclarator() {
        const PT = this.PT;
        const PK = this.PK;
        if (ATTR.has(PT[this.P])) this.ccAttrs();
        if (PT[this.P] === "*" || PT[this.P] === "^") {
            const n = this.ccNode("pointer_declarator", this.P++);
            while (QUAL.has(PT[this.P]) || PT[this.P] === "_Atomic" || PT[this.P] === "__attribute__") {
                if (PT[this.P] === "__attribute__") this.ccAttrs();
                else this.P++;
            }
            this.ccAdd(n, this.ccDeclarator());
            return n;
        }
        const at = this.P;
        let d = 0;
        let name = "";
        let t = 0;
        let isfn = 0;
        this.DNAME = "";
        this.DTOK = 0;
        this.DFN = 0;
        if (PK[this.P] === 1 && !KEYW.has(PT[this.P])) {
            d = this.ccNode("identifier", this.P);
            this.NV[d] = PT[this.P];
            name = PT[this.P];
            t = this.P;
            this.P++;
        } else if (PT[this.P] === "(" && (
            PT[this.P + 1] === "*" || PT[this.P + 1] === "(" || PT[this.P + 1] === "^" ||
            PT[this.P + 1] === "__attribute__" ||
            (PK[this.P + 1] === 1 && !this.ccTypeStart(this.P + 1) && !STOR.has(PT[this.P + 1]) &&
             (PT[this.P + 2] === ")" || PT[this.P + 2] === "(" || PT[this.P + 2] === "["))
        )) {
            const n = this.ccNode("parenthesized_declarator", this.P++);
            this.ccAdd(n, this.ccDeclarator());
            name = this.DNAME;
            t = this.DTOK;
            isfn = this.DFN;
            this.ccExpect(")");
            d = n;
        }
        while (true) {
            if (ATTR.has(PT[this.P])) this.ccAttrs();
            if (PT[this.P] === "[") {
                const n = this.ccNode("array_declarator", at);
                this.ccAdd(n, d);
                this.P++;
                while (QUAL.has(PT[this.P]) || PT[this.P] === "static") this.P++;
                if (PT[this.P] === "*" && PT[this.P + 1] === "]") this.P++;
                if (PT[this.P] !== "]") this.ccAdd(n, this.ccAssignment());
                this.ccExpect("]");
                d = n;
            } else if (PT[this.P] === "(") {
                const n = this.ccNode("function_declarator", at);
                this.ccAdd(n, d);
                const plist = this.ccParameters();
                this.ccAdd(n, plist);
                if (!isfn && d && this.NK[d] === "identifier") { isfn = 1; this.PLIST = plist; }
                d = n;
            } else break;
        }
        this.DNAME = name;
        this.DTOK = t;
        this.DFN = isfn;
        return d;
    }

    ccParameters() {
        const PT = this.PT;
        const n = this.ccNode("parameter_list", this.P++);
        while (this.P <= this.N && PT[this.P] !== ")") {
            if (PT[this.P] === "...") {
                this.ccAdd(n, this.ccNode("variadic_parameter", this.P++));
            } else {
                const m = this.ccNode("parameter_declaration", this.P);
                const v = this.P;
                this.ccSpecifiers(m);
                if (PT[this.P] !== "," && PT[this.P] !== ")") this.ccAdd(m, this.ccDeclarator());
                else this.DNAME = "";
                this.ccAttrs();
                if (this.P === v) { this.ccErr("bad parameter"); break; }
                this.ccAdd(n, m);
            }
            if (PT[this.P] !== ",") break;
            this.P++;
        }
        if (PT[this.P] !== ")") {
            this.ccErr("expected ')' after parameters");
            while (this.P <= this.N && PT[this.P] !== ")" && PT[this.P] !== "{" && PT[this.P] !== ";") this.P++;
        }
        if (PT[this.P] === ")") this.P++;
        return n;
    }

    ccParamNames(plist) {
        for (let m = this.NC[plist]; m; m = this.NX[m]) {
            for (let c = this.NC[m]; c; c = this.NX[c]) {
                let x = c;
                while (x && this.NK[x] !== "identifier" && this.NK[x].endsWith("declarator")) x = this.NC[x];
                if (x && this.NK[x] === "identifier") this.ccShadow(this.NV[x], 2);
            }
        }
    }

    ccTypeName() {
        const n = this.ccNode("type_descriptor", this.P);
        this.TYPECTX = 1;
        this.ccSpecifiers(n);
        const t = this.PT[this.P];
        if (t === "*" || t === "(" || t === "[") this.ccAdd(n, this.ccDeclarator());
        return n;
    }

    ccInitializer() {
        const PT = this.PT;
        const PK = this.PK;
        if (PT[this.P] !== "{") return this.ccAssignment();
        const n = this.ccNode("initializer_list", this.P++);
        while (this.P <= this.N && PT[this.P] !== "}") {
            if ((PT[this.P] === "." && PK[this.P + 1] === 1) || PT[this.P] === "[") {
                const m = this.ccNode("initializer_pair", this.P);
                while (PT[this.P] === "." || PT[this.P] === "[") {
                    if (PT[this.P] === ".") this.P += 2;
                    else {
                        this.P++;
                        this.ccAdd(m, this.ccConditional());
                        if (PT[this.P] === "...") { this.P++; this.ccAdd(m, this.ccConditional()); }
                        this.ccExpect("]");
                    }
                }
                if (PT[this.P] === "=") this.P++;
                this.ccAdd(m, this.ccInitializer());
                this.ccAdd(n, m);
            } else if (PK[this.P] === 1 && PT[this.P + 1] === ":") {
                this.P += 2;
                this.ccAdd(n, this.ccInitializer());
            } else {
                this.ccAdd(n, this.ccInitializer());
            }
            if (PT[this.P] !== ",") break;
            this.P++;
        }
        if (PT[this.P] !== "}") {
            this.ccErr("expected '}' in initializer");
            while (this.P <= this.N && PT[this.P] !== "}" && PT[this.P] !== ";") this.P++;
        }
        if (PT[this.P] === "}") this.P++;
        return n;
    }

    ccStaticAssert() {
        const n = this.ccNode("static_assert_declaration", this.P++);
        if (this.PT[this.P] === "(") this.ccBalanced();
        if (this.PT[this.P] === ";") this.P++;
        return n;
    }

    ccDeclaration(top) {
        const PT = this.PT;
        const PK = this.PK;
        if (PT[this.P] === "_Static_assert" || PT[this.P] === "static_assert") return this.ccStaticAssert();
        if (top && PK[this.P] === 1 && PT[this.P + 1] === "(" && !KEYW.has(PT[this.P]) &&
            !SPEC.has(PT[this.P]) && !QUAL.has(PT[this.P]) && !STOR.has(PT[this.P]) && !this.ccIsTypeName(PT[this.P])) {
            const mc = this.ccMacroCall();
            if (mc) return mc;
        }
        const v = this.P;
        const n = this.ccNode("declaration", this.P);
        this.ccSpecifiers(n);
        const flags = this.FLAGS;
        if (PT[this.P] === ";") { this.P++; return n; }
        const isTypedef = flags.indexOf(" typedef") >= 0;
        const isStatic = flags.indexOf(" static") >= 0 ? 1 : 0;
        while (this.P <= this.N) {
            const k = this.P;
            const d = this.ccDeclarator();
            const name = this.DNAME;
            const t = this.DTOK;
            const isfn = this.DFN;
            const plist = this.PLIST;
            while (isfn && PK[this.P] === 1 && PT[this.P + 1] === "(" && !KEYW.has(PT[this.P]) && !this.ccIsTypeName(PT[this.P])) {
                this.P++;
                this.ccBalanced();
            }
            if (ATTR.has(PT[this.P])) this.ccAttrs();
            if (top && isfn && PT[this.P] !== ";" && PT[this.P] !== "," && PT[this.P] !== "=") {
                this.NK[n] = "function_definition";
                this.ccAdd(n, d);
                const o = this.OUT[t];
                this.ccShadow(name, 1);
                const mark = this.NU;
                this.CURFN = name;
                this.ccParamNames(plist);
                while (this.P <= this.N && PT[this.P] !== "{" && this.ccDeclStart()) this.ccAdd(n, this.ccDeclaration(0));
                if (PT[this.P] === "{") this.ccAdd(n, this.ccCompound());
                else { this.ccErr("expected function body"); this.ccRecover(); }
                const endTok = this.OUT[this.P - 1 <= this.N ? this.P - 1 : this.N];
                const om = this.tokMac(o);
                this.ccRow("F", name + "\t" + this.FNAME[this.tokFid(o)] + "\t" + this.tokLine(o) + "\t" + this.tokLine(endTok) + "\t" + isStatic + "\t" + (om !== "" ? om : "-"));
                this.CURFN = "";
                this.ccUnwind(mark);
                return n;
            }
            if (PT[this.P] === "=") {
                const m = this.ccNode("init_declarator", k);
                this.ccAdd(m, d);
                this.P++;
                if (name !== "") this.ccShadow(name, isTypedef ? 0 : isfn ? 1 : 2);
                this.ccAdd(m, this.ccInitializer());
                this.ccAdd(n, m);
            } else {
                this.ccAdd(n, d);
                if (name !== "") this.ccShadow(name, isTypedef ? 0 : isfn ? 1 : 2);
            }
            if (name !== "" && top) {
                const o = this.OUT[t];
                const q = isTypedef ? "T\ttypedef" : isfn ? "P" : "G";
                this.ccRow(q, name + "\t" + this.FNAME[this.tokFid(o)] + "\t" + this.tokLine(o));
                if (isTypedef) this.GT.add(name);
            }
            if (PT[this.P] !== ",") break;
            this.P++;
        }
        if (PT[this.P] === ";") this.P++;
        else {
            this.ccErr("expected ';' after declaration");
            if (this.P === v) this.P++;
            this.ccRecover();
        }
        return n;
    }

    ccMacroCall() {
        const PT = this.PT;
        let d = 0;
        let j = this.P + 1;
        for (; j <= this.N; j++) {
            const t = PT[j];
            if (t === "(") d++;
            else if (t === ")" && --d === 0) break;
        }
        const t = PT[j + 1];
        if (t !== ";" && !(t === "{" && PT[this.P + 2] !== "*" && !this.ccTypeStart(this.P + 2))) return 0;
        const n = this.ccNode("expression_statement", this.P);
        this.P = j + 1;
        if (t === ";") this.P++;
        else this.ccAdd(n, this.ccCompound());
        return n;
    }

    ccUnit() {
        const PT = this.PT;
        const n = this.ccNode("translation_unit", 1);
        while (this.P <= this.N) {
            const v = this.P;
            const t = PT[this.P];
            if (t === ";" || t === "}") this.P++;
            else if (t === "asm" || t === "__asm__" || t === "__asm") {
                this.ccAttrs();
                if (PT[this.P] === ";") this.P++;
            } else {
                this.ccAdd(n, this.ccDeclaration(1));
            }
            if (this.P === v) this.P++;
        }
        return n;
    }

    ccCompound() {
        const PT = this.PT;
        const n = this.ccNode("compound_statement", this.P++);
        const mark = this.NU;
        while (this.P <= this.N && PT[this.P] !== "}") {
            const v = this.P;
            this.ccAdd(n, this.ccStatement());
            if (this.P === v) { this.ccErr("unexpected token"); this.P++; }
        }
        this.ccExpect("}");
        this.ccUnwind(mark);
        return n;
    }

    ccParen(n) {
        if (this.ccExpect("(")) {
            this.ccAdd(n, this.ccExpression());
            if (!this.ccExpect(")")) this.ccRecover();
        }
    }

    ccSemi() {
        if (this.PT[this.P] === ";") { this.P++; return; }
        this.ccErr("expected ';'");
        this.ccRecover();
    }

    ccStatement() {
        const PT = this.PT;
        const PK = this.PK;
        const t = PT[this.P];
        if (t === "__attribute__") {
            const s = this.P;
            this.ccAttrs();
            const nt = PT[this.P];
            if (nt === "return" || nt === ";" || nt === "goto") return this.ccStatement();
            this.P = s;
        }
        if (t === "{") return this.ccCompound();
        if (t === ";") {
            if (this.mode === "events") return this.ccNode("expression_statement", this.P++);
            this.P++;
            return 0;
        }
        if (t === "[" && PT[this.P + 1] === "[") { this.ccAttrs(); return this.ccStatement(); }
        if (PK[this.P] === 1) {
            if (PT[this.P + 1] === ":" && !KEYW.has(t)) {
                const n = this.ccNode("labeled_statement", this.P);
                this.NV[n] = t;
                this.P += 2;
                this.ccAttrs();
                if (PT[this.P] !== "}") this.ccAdd(n, this.ccStatement());
                return n;
            }
            if (t === "if") {
                const n = this.ccNode("if_statement", this.P++);
                this.ccParen(n);
                this.ccAdd(n, this.ccStatement());
                if (PT[this.P] === "else") {
                    const m = this.ccNode("else_clause", this.P++);
                    this.ccAdd(m, this.ccStatement());
                    this.ccAdd(n, m);
                }
                return n;
            }
            if (t === "while" || t === "switch") {
                const n = this.ccNode(t + "_statement", this.P++);
                this.ccParen(n);
                this.ccAdd(n, this.ccStatement());
                return n;
            }
            if (t === "for") {
                const n = this.ccNode("for_statement", this.P++);
                const mark = this.NU;
                this.ccExpect("(");
                if (this.ccDeclStart()) this.ccAdd(n, this.ccDeclaration(0));
                else { if (PT[this.P] !== ";") this.ccAdd(n, this.ccExpression()); this.ccSemi(); }
                if (PT[this.P] !== ";") this.ccAdd(n, this.ccExpression());
                this.ccSemi();
                if (PT[this.P] !== ")") this.ccAdd(n, this.ccExpression());
                this.ccExpect(")");
                this.ccAdd(n, this.ccStatement());
                this.ccUnwind(mark);
                return n;
            }
            if (t === "do") {
                const n = this.ccNode("do_statement", this.P++);
                this.ccAdd(n, this.ccStatement());
                this.ccExpect("while");
                this.ccParen(n);
                this.ccSemi();
                return n;
            }
            if (t === "return") {
                const n = this.ccNode("return_statement", this.P++);
                if (PT[this.P] !== ";") this.ccAdd(n, this.ccExpression());
                this.ccSemi();
                return n;
            }
            if (t === "case" || t === "default") {
                const n = this.ccNode("case_statement", this.P++);
                this.NV[n] = t;
                if (t === "case") {
                    this.ccAdd(n, this.ccConditional());
                    if (PT[this.P] === "...") { this.P++; this.ccAdd(n, this.ccConditional()); }
                }
                this.ccExpect(":");
                while (PT[this.P] !== "}" && PT[this.P] !== "case" && PT[this.P] !== "default" && this.P <= this.N) {
                    this.ccAdd(n, this.ccStatement());
                }
                return n;
            }
            if (t === "break" || t === "continue") {
                const n = this.ccNode(t + "_statement", this.P++);
                this.ccSemi();
                return n;
            }
            if (t === "goto") {
                const n = this.ccNode("goto_statement", this.P++);
                if (PT[this.P] === "*") { this.P++; this.ccAdd(n, this.ccExpression()); }
                else { this.NV[n] = PT[this.P]; this.P++; }
                this.ccSemi();
                return n;
            }
            if (t === "asm" || t === "__asm__" || t === "__asm") {
                const n = this.ccNode("gnu_asm_expression", this.P++);
                while (PT[this.P] === "volatile" || PT[this.P] === "__volatile__" || PT[this.P] === "goto" || PT[this.P] === "inline") this.P++;
                if (PT[this.P] === "(") this.ccBalanced();
                this.ccSemi();
                return n;
            }
        }
        if (this.ccDeclStart()) return this.ccDeclaration(0);
        const n = this.ccNode("expression_statement", this.P);
        this.ccAdd(n, this.ccExpression());
        if (PT[this.P] === ";") this.P++;
        else if (PT[this.P] !== "{") { this.ccErr("expected ';' after expression"); this.ccRecover(); }
        return n;
    }

    ccExpression() {
        let a = this.ccAssignment();
        while (this.PT[this.P] === ",") {
            const n = this.ccNode("comma_expression", a ? this.NBEG[a] : this.P);
            this.P++;
            this.ccAdd(n, a);
            this.ccAdd(n, this.ccAssignment());
            a = n;
        }
        return a;
    }

    ccAssignment() {
        const PT = this.PT;
        const PK = this.PK;
        if (PK[this.P + 1] === 5 && CLOSER.has(PT[this.P + 1])) {
            const t = PT[this.P];
            if (PK[this.P] === 1 && !KEYW.has(t) && !SPEC.has(t) && !QUAL.has(t)) {
                const n = this.ccNode("identifier", this.P++);
                this.NV[n] = t;
                return n;
            }
            if (PK[this.P] === 2) {
                const n = this.ccNode("number_literal", this.P++);
                this.NV[n] = t;
                return n;
            }
        }
        const a = this.ccConditional();
        if (PK[this.P] === 5 && ASSIGN.has(PT[this.P])) {
            const n = this.ccNode("assignment_expression", a ? this.NBEG[a] : this.P);
            this.NV[n] = PT[this.P++];
            this.ccAdd(n, a);
            this.ccAdd(n, this.ccInitializer());
            return n;
        }
        return a;
    }

    ccConditional() {
        const a = this.ccBinary(1);
        if (this.PT[this.P] === "?") {
            const n = this.ccNode("conditional_expression", a ? this.NBEG[a] : this.P);
            this.P++;
            this.ccAdd(n, a);
            if (this.PT[this.P] !== ":") this.ccAdd(n, this.ccExpression());
            this.ccExpect(":");
            this.ccAdd(n, this.ccConditional());
            return n;
        }
        return a;
    }

    ccBinary(minp) {
        let a = this.ccCastExpr();
        const PT = this.PT;
        const PK = this.PK;
        while (PK[this.P] === 5) {
            const op = PT[this.P];
            const p = BINPREC.get(op);
            if (p === undefined || p < minp) break;
            const n = this.ccNode("binary_expression", a ? this.NBEG[a] : this.P);
            this.P++;
            this.NV[n] = op;
            this.ccAdd(n, a);
            this.ccAdd(n, this.ccBinary(p + 1));
            a = n;
        }
        return a;
    }

    ccCastExpr() {
        if (this.PT[this.P] === "(" && this.ccIsCast()) {
            const at = this.P++;
            const ty = this.ccTypeName();
            this.ccExpect(")");
            if (this.PT[this.P] === "{") {
                const n = this.ccNode("compound_literal_expression", at);
                this.ccAdd(n, ty);
                this.ccAdd(n, this.ccInitializer());
                return this.ccPostfix(n);
            }
            const n = this.ccNode("cast_expression", at);
            this.ccAdd(n, ty);
            this.ccAdd(n, this.ccCastExpr());
            return n;
        }
        return this.ccUnary();
    }

    ccIsCast() {
        const PT = this.PT;
        const PK = this.PK;
        const i = this.P + 1;
        if (this.ccTypeStart(i)) {
            if (this.VAR.get(PT[i])) return false;
            return true;
        }
        if (PK[i] !== 1 || KEYW.has(PT[i]) || this.VAR.get(PT[i])) return false;
        let j = i + 1;
        while (PT[j] === "*" || QUAL.has(PT[j])) j++;
        if (PT[j] !== ")") return false;
        if (j > i + 1) return true;
        const nk = PK[j + 1];
        return nk === 1 || nk === 2 || nk === 3 || nk === 4 || PT[j + 1] === "{";
    }

    ccUnary() {
        const PT = this.PT;
        const t = PT[this.P];
        if (t === "++" || t === "--") {
            const n = this.ccNode("update_expression", this.P++);
            this.NV[n] = t;
            this.ccAdd(n, this.ccUnary());
            return n;
        }
        if (t === "&" || t === "*") {
            const n = this.ccNode("pointer_expression", this.P++);
            this.NV[n] = t;
            this.ccAdd(n, this.ccCastExpr());
            return n;
        }
        if (t === "-" || t === "+" || t === "!" || t === "~" || t === "__real__" || t === "__imag__") {
            const n = this.ccNode("unary_expression", this.P++);
            this.NV[n] = t;
            this.ccAdd(n, this.ccCastExpr());
            return n;
        }
        if (t === "&&" && this.PK[this.P + 1] === 1) {
            const n = this.ccNode("label_address_expression", this.P++);
            this.NV[n] = PT[this.P++];
            return n;
        }
        if (t === "sizeof" || t === "_Alignof" || t === "alignof" || t === "__alignof__" || t === "__alignof") {
            const n = this.ccNode(t === "sizeof" ? "sizeof_expression" : "alignof_expression", this.P++);
            if (PT[this.P] === "(" && this.ccTypeStart(this.P + 1)) {
                this.P++;
                this.ccAdd(n, this.ccTypeName());
                this.ccExpect(")");
                if (PT[this.P] === "{") this.ccAdd(n, this.ccPostfix(this.ccInitializer()));
            } else {
                this.ccAdd(n, this.ccUnary());
            }
            return n;
        }
        if (t === "__extension__") { this.P++; return this.ccCastExpr(); }
        return this.ccPostfix(this.ccPrimary());
    }

    ccStrTail() {
        const PT = this.PT;
        const PK = this.PK;
        while (PK[this.P] === 3 || (PK[this.P] === 1 && RE_STR_MACRO.test(PT[this.P]))) this.P++;
    }

    ccPrimary() {
        const PT = this.PT;
        const PK = this.PK;
        const t = PT[this.P];
        const k = PK[this.P];
        if (k === 1) {
            if (t === "_Generic") {
                const n = this.ccNode("generic_expression", this.P++);
                this.ccExpect("(");
                this.ccAdd(n, this.ccAssignment());
                while (PT[this.P] === ",") {
                    this.P++;
                    if (PT[this.P] === "default") this.P++;
                    else this.ccAdd(n, this.ccTypeName());
                    this.ccExpect(":");
                    this.ccAdd(n, this.ccAssignment());
                }
                this.ccExpect(")");
                return n;
            }
            if (t === "true" || t === "false" || t === "nullptr") {
                const n = this.ccNode(t === "nullptr" ? "null" : t, this.P++);
                this.NV[n] = t;
                return n;
            }
            if (PK[this.P + 1] === 3 && RE_UPPER_MACRO.test(t)) {
                const n = this.ccNode("string_literal", this.P++);
                this.NV[n] = t;
                this.ccStrTail();
                return n;
            }
            if (KEYW.has(t) || SPEC.has(t) || QUAL.has(t)) {
                if (SPEC.has(t) || QUAL.has(t) || t === "struct" || t === "union" || t === "enum" || t === "typeof" || t === "__typeof__") {
                    return this.ccTypeName();
                }
                this.ccErr("unexpected keyword");
                return 0;
            }
            const n = this.ccNode("identifier", this.P++);
            this.NV[n] = t;
            return n;
        }
        if (k === 2) { const n = this.ccNode("number_literal", this.P++); this.NV[n] = t; return n; }
        if (k === 4) { const n = this.ccNode("char_literal", this.P++); this.NV[n] = t; return n; }
        if (k === 3) {
            const n = this.ccNode("string_literal", this.P++);
            this.NV[n] = t;
            this.ccStrTail();
            return n;
        }
        if (t === "(") {
            if (PT[this.P + 1] === "{") {
                const n = this.ccNode("statement_expression", this.P++);
                this.ccAdd(n, this.ccCompound());
                this.ccExpect(")");
                return n;
            }
            const n = this.ccNode("parenthesized_expression", this.P++);
            this.ccAdd(n, this.ccExpression());
            this.ccExpect(")");
            return n;
        }
        if (t === "{") return this.ccInitializer();
        this.ccErr("expected expression");
        return 0;
    }

    ccPostfix(a) {
        const PT = this.PT;
        while (a) {
            const t = PT[this.P];
            if (t === "(") {
                const n = this.ccNode("call_expression", this.NBEG[a]);
                this.ccAdd(n, a);
                const callee = this.NK[a] === "identifier" ? this.NV[a] : "";
                const o = this.OUT[this.NBEG[a]];
                if (callee !== "") {
                    const ind = (this.VAR.get(callee) === 2 && this.CURFN !== "") ? 1 : 0;
                    const om = this.tokMac(o);
                    this.ccRow("C", callee + "\t" + this.FNAME[this.tokFid(o)] + "\t" + this.tokLine(o) + "\t" + (this.CURFN === "" ? "-" : this.CURFN) + "\t" + ind + "\t" + (om !== "" ? om : "-"));
                }
                const args = this.ccNode("argument_list", this.P++);
                while (this.P <= this.N && PT[this.P] !== ")") {
                    if (this.ccTypeStart(this.P) && !this.VAR.get(PT[this.P])) this.ccAdd(args, this.ccTypeName());
                    else this.ccAdd(args, this.ccAssignment());
                    if (PT[this.P] !== ",") break;
                    this.P++;
                }
                if (PT[this.P] !== ")") {
                    this.ccErr("expected ')' after arguments");
                    while (this.P <= this.N && PT[this.P] !== ")" && PT[this.P] !== ";" && PT[this.P] !== "}") this.P++;
                }
                if (PT[this.P] === ")") this.P++;
                this.ccAdd(n, args);
                a = n;
            } else if (t === "[") {
                const n = this.ccNode("subscript_expression", this.NBEG[a]);
                this.P++;
                this.ccAdd(n, a);
                this.ccAdd(n, this.ccExpression());
                this.ccExpect("]");
                a = n;
            } else if (t === "." || t === "->") {
                const n = this.ccNode("field_expression", this.NBEG[a]);
                this.P++;
                this.NV[n] = t + PT[this.P];
                this.P++;
                this.ccAdd(n, a);
                a = n;
            } else if (t === "++" || t === "--") {
                const n = this.ccNode("update_expression", this.NBEG[a]);
                this.NV[n] = t;
                this.P++;
                this.ccAdd(n, a);
                a = n;
            } else break;
        }
        return a;
    }

    ccDump(root, lines, onOut) {
        const NV = this.NV;
        const NK = this.NK;
        const NBEG = this.NBEG;
        const NC = this.NC;
        const NX = this.NX;
        const OUT = this.OUT;
        const NOUT = this.NOUT;
        const P_TL = this.P_TL;
        const E_TL = this.E_TL;
        const walk = (n, d) => {
            const pad = d < PADS.length ? PADS[d] : getPad(d);
            const nv = NV[n];
            const beg = NBEG[n];
            let ln = "";
            if (beg >= 1 && beg <= NOUT) {
                const t = OUT[beg];
                ln = t >= PERM_OFF ? P_TL[t - PERM_OFF] : E_TL[t];
            }
            lines.push(pad + NK[n] + (nv !== null ? " " + nv : "") + " @" + ln);
            if (onOut && lines.length >= 2048) {
                onOut(lines.join("\n") + "\n");
                lines.length = 0;
            }
            for (let c = NC[n]; c; c = NX[c]) walk(c, d + 1);
        };
        walk(root, 0);
    }

    // ---- Events Emitter ----

    evLine(i) {
        if (this.N === 0) return "";
        const idx = i > this.N ? this.N : i < 1 ? 1 : i;
        const t = this.OUT[idx];
        return t >= PERM_OFF ? this.P_TL[t - PERM_OFF] : this.E_TL[t];
    }

    evTokLine(i) {
        const t = this.OUT[i];
        return t >= PERM_OFF ? this.P_TL[t - PERM_OFF] : this.E_TL[t];
    }

    evGap(n, kind, i, lines, cb) {
        let t = this.PT[i];
        const pk = this.PK[i];
        if (GAPK.has(kind)) {
            if (kind === "initializer_pair") {
                if (t === ".") {
                    const ln = this.evLine(i);
                    if (cb) { cb("O", "field_designator", "designator", ln); cb("T", t); }
                    else { lines.push("O\tfield_designator\tdesignator\t" + ln); lines.push("T\t" + t); }
                    return;
                }
                if (pk === 1 && this.PT[i - 1] === ".") {
                    const tl = this.evTokLine(i);
                    const ln = this.evLine(i);
                    if (cb) { cb("V", "field_identifier", "", tl, t); cb("C", ln); }
                    else { lines.push("V\tfield_identifier\t\t" + tl + "\t" + t); lines.push("C\t" + ln); }
                    return;
                }
            } else if (pk === 1 && !KEYW.has(t)) {
                if (kind === "field_expression") {
                    if (i > this.NBEG[n]) {
                        const tl = this.evTokLine(i);
                        if (cb) cb("V", "field_identifier", "field", tl, t);
                        else lines.push("V\tfield_identifier\tfield\t" + tl + "\t" + t);
                        return;
                    }
                } else if (kind === "labeled_statement" || kind === "goto_statement") {
                    const tl = this.evTokLine(i);
                    if (cb) cb("V", "statement_identifier", "label", tl, t);
                    else lines.push("V\tstatement_identifier\tlabel\t" + tl + "\t" + t);
                    return;
                } else if (kind === "enumerator") {
                    if (i === this.NBEG[n]) {
                        const tl = this.evTokLine(i);
                        if (cb) cb("V", "identifier", "name", tl, t);
                        else lines.push("V\tidentifier\tname\t" + tl + "\t" + t);
                        return;
                    }
                } else {
                    const tl = this.evTokLine(i);
                    if (cb) cb("V", "type_identifier", "name", tl, t);
                    else lines.push("V\ttype_identifier\tname\t" + tl + "\t" + t);
                    return;
                }
            }
        }
        if (pk === 1) {
            if (t === "_Atomic" || (QUAL.has(t) && ISDECL.has(kind))) {
                const ln = this.evLine(i);
                if (cb) { cb("O", "type_qualifier", "", ln); cb("T", t); cb("C", ln); }
                else { lines.push("O\ttype_qualifier\t\t" + ln); lines.push("T\t" + t); lines.push("C\t" + ln); }
                return;
            }
        } else if (pk === 3 && RE_CTRL_WS.test(t)) {
            t = t.replace(RE_CTRL_WS, " ");
        }
        if (cb) cb("T", t);
        else lines.push("T\t" + t);
    }

    evRole(cls, ck, k, semis, quest, colon, closed) {
        switch (cls) {
        case 1: return k === 1 ? "condition" : ck === "else_clause" ? "alternative" : "consequence";
        case 2: return closed ? "body" : semis === 0 ? "initializer" : semis === 1 ? "condition" : "update";
        case 3: return colon ? "alternative" : quest ? "consequence" : "condition";
        case 4: return ck === "type_descriptor" ? "type" : "value";
        case 5: return k === 1 && (ck === "identifier" || ISDECL.has(ck)) ? "declarator" : "size";
        case 6: return ck === "parameter_list" ? "parameters" : "declarator";
        case 7: return k === 1 && !colon ? "value" : "";
        case 8: return ck === "field_declaration_list" || ck === "enumerator_list" ? "body" : "";
        case 9:
            if (ck === "compound_statement") return "body";
            if (ck === "identifier" || ISDECL.has(ck)) return "declarator";
            if (ck === "struct_specifier" || ck === "union_specifier" || ck === "enum_specifier" ||
                ck === "typeof_specifier" || ck === "primitive_type" || ck === "type_identifier") return "type";
        }
        return "";
    }

    evNamed(n) {
        if (this.NK[n] === "identifier") return true;
        for (let c = this.NC[n]; c; c = this.NX[c]) {
            const ck = this.NK[c];
            if ((ck === "identifier" || ISDECL.has(ck)) && this.evNamed(c)) return true;
        }
        return false;
    }

    evString(kind, role, i, lines, cb) {
        const v = this.PT[i];
        const q = kind === "char_literal" ? "'" : '"';
        const ln = this.evLine(i);
        if (cb) cb("O", kind, role, ln);
        else lines.push("O\t" + kind + "\t" + role + "\t" + ln);
        const m = RE_QUOTED.exec(v);
        if (m) {
            const inner = v.slice(m.index + 1, m.index + m[0].length - 1).replace(RE_CTRL_WS, " ");
            const ck = kind === "char_literal" ? "character" : "string_content";
            const tl = this.evTokLine(i);
            if (cb) { cb("T", q); cb("V", ck, "", tl, inner); cb("T", q); }
            else { lines.push("T\t" + q); lines.push("V\t" + ck + "\t\t" + tl + "\t" + inner); lines.push("T\t" + q); }
        } else {
            if (cb) cb("T", v);
            else lines.push("T\t" + v);
        }
        if (cb) cb("C", ln);
        else lines.push("C\t" + ln);
    }

    evWalk(n, role, idrole, lines, cb, onOut) {
        if (!cb && onOut && lines.length >= 2048) {
            onOut(lines.join("\n") + "\n");
            lines.length = 0;
        }
        let kind = this.NK[n];
        let i = this.NBEG[n];
        const nv = this.NV[n];
        if (LEAFK.has(kind) && !this.NC[n] && nv !== null) {
            if (kind === "identifier") {
                if (nv === "NULL") {
                    const ln = this.evLine(i);
                    if (cb) { cb("O", "null", role, ln); cb("T", this.PT[i]); cb("C", ln); }
                    else { lines.push("O\tnull\t" + role + "\t" + ln); lines.push("T\t" + this.PT[i]); lines.push("C\t" + ln); }
                    return i;
                }
                const k = idrole !== "" ? idrole : kind;
                const tl = this.evTokLine(i);
                if (cb) cb("V", k, role, tl, nv);
                else lines.push("V\t" + k + "\t" + role + "\t" + tl + "\t" + nv);
                return i;
            }
            if (kind === "type_identifier") {
                const k = PRIM.has(nv) ? "primitive_type" : kind;
                const tl = this.evTokLine(i);
                if (cb) cb("V", k, role, tl, nv);
                else lines.push("V\t" + k + "\t" + role + "\t" + tl + "\t" + nv);
                return i;
            }
            if (kind === "char_literal") {
                this.evString(kind, role, i, lines, cb);
                return i;
            }
            if (kind === "string_literal") {
                let e = i;
                while (this.PK[e + 1] === 3) e++;
                if (e === i) { this.evString(kind, role, i, lines, cb); return i; }
                const l1 = this.evLine(i);
                if (cb) cb("O", "concatenated_string", role, l1);
                else lines.push("O\tconcatenated_string\t" + role + "\t" + l1);
                for (let k = i; k <= e; k++) {
                    if (this.PK[k] === 3) this.evString(kind, "", k, lines, cb);
                    else if (cb) cb("T", this.PT[k]);
                    else lines.push("T\t" + this.PT[k]);
                }
                const l2 = this.evLine(e);
                if (cb) cb("C", l2);
                else lines.push("C\t" + l2);
                return e;
            }
            const tl = this.evTokLine(i);
            if (cb) cb("V", kind, role, tl, nv);
            else lines.push("V\t" + kind + "\t" + role + "\t" + tl + "\t" + nv);
            return i;
        }
        if (kind === "declaration") {
            let c = this.NC[n];
            if (c && !this.NX[c] && RCLS.get(this.NK[c]) === 8) {
                let e = this.evWalk(c, role, "", lines, cb, onOut);
                while (this.PT[e + 1] === ";" && e < this.N) {
                    const tok = this.PT[++e];
                    if (cb) cb("T", tok);
                    else lines.push("T\t" + tok);
                }
                return e;
            }
            for (; c; c = this.NX[c]) {
                if (this.NK[c] === "storage_class_specifier" && this.NV[c] === "typedef") kind = "type_definition";
            }
        }
        let ids = idrole;
        if (kind === "field_declaration") ids = "field_identifier";
        else if (kind === "type_definition") ids = "type_identifier";
        else if (NOIDS.has(kind)) ids = "";
        if (ABSK.has(kind) && !this.evNamed(n)) kind = "abstract_" + kind;
        const oln = this.evLine(i);
        if (cb) cb("O", kind, role, oln);
        else lines.push("O\t" + kind + "\t" + role + "\t" + oln);

        let end = i - 1;
        let k = 0;
        let semis = 0, quest = 0, colon = 0, closed = 0, depth = 0;
        const simple = R1.has(kind);
        const cls = simple ? 0 : (RCLS.get(kind) || 0);
        const decl = ISDECL.has(kind);
        const PT = this.PT;
        const PK = this.PK;
        const MATCH = this.MATCH;

        for (let c = this.NC[n]; c; c = this.NX[c]) {
            const cbeg = this.NBEG[c];
            for (; i < cbeg; i++) {
                const v = PT[i];
                if ((PK[i] === 5 || v === "__attribute__") && GAPOP.has(v)) {
                    if (v === "(") { depth++; if (MATCH[i] > end) end = MATCH[i]; }
                    else if (v === ")") { if (--depth === 0 && cls === 2) closed = 1; }
                    else if (v === ";") { if (depth === 1) semis++; }
                    else if (v === "?") quest = 1;
                    else if (v === ":") colon = 1;
                    else if (v === "__attribute__") { if (MATCH[i + 1]) { i = MATCH[i + 1]; continue; } }
                    else { if (MATCH[i] > end) end = MATCH[i]; }
                }
                this.evGap(n, kind, i, lines, cb);
            }
            const ck = this.NK[c];
            k++;
            let r = "";
            if (simple) r = k === 1 ? R1.get(kind) : R2.get(kind);
            else if (cls) {
                if (kind === "type_definition" && ck === "storage_class_specifier" && this.NV[c] === "typedef") {
                    const tok = PT[this.NBEG[c]];
                    if (cb) cb("T", tok);
                    else lines.push("T\t" + tok);
                    i = this.NBEG[c] + 1;
                    k--;
                    continue;
                }
                r = this.evRole(cls, ck, k, semis, quest, colon, closed);
            }
            const e = this.evWalk(c, r, (decl || r === "declarator") ? ids : "", lines, cb, onOut);
            if (cls === 2 && ck === "declaration") { semis = 1; depth = 1; }
            if (e > end) end = e;
            if (e >= i) i = e + 1;
        }
        for (; i <= end || i === this.NBEG[n]; i++) {
            const v = PT[i];
            if ((PK[i] === 5 || v === "__attribute__") && GAPOP.has(v)) {
                if (v === "__attribute__") {
                    if (MATCH[i + 1]) { i = MATCH[i + 1]; if (i > end) end = i; continue; }
                } else if (MATCH[i] > end) {
                    end = MATCH[i];
                }
            }
            this.evGap(n, kind, i, lines, cb);
            if (i > end) end = i;
        }
        i--;
        if (i < end) i = end;
        if (TAILK.has(kind)) {
            if (kind === "field_expression") {
                if (PT[i + 1] === "." || PT[i + 1] === "->") {
                    this.evGap(n, kind, i + 1, lines, cb);
                    this.evGap(n, kind, i + 2, lines, cb);
                    i += 2;
                }
            } else if (kind === "update_expression") {
                if (PT[i + 1] === "++" || PT[i + 1] === "--") {
                    const tok = PT[++i];
                    if (cb) cb("T", tok);
                    else lines.push("T\t" + tok);
                }
            } else if (kind === "array_declarator" || kind === "abstract_array_declarator") {
                while (PT[i + 1] === "[" && MATCH[i + 1]) {
                    const e = MATCH[i + 1];
                    while (i < e) this.evGap(n, kind, ++i, lines, cb);
                }
            } else if (this.NV[n] !== null && i === this.NBEG[n]) {
                this.evGap(n, kind, ++i, lines, cb);
            }
        }
        if (SEMI.has(kind) && PT[i + 1] === ";" && i < this.N) {
            const tok = PT[++i];
            if (cb) cb("T", tok);
            else lines.push("T\t" + tok);
        }
        const cln = this.evLine(i);
        if (cb) cb("C", cln);
        else lines.push("C\t" + cln);
        return i;
    }

    evDirectives(lines, cb) {
        for (let i = 0; i < this.ROW.length; i++) {
            const a = this.ROW[i].split("\t");
            if (a[0] === "N") {
                const ln = cb ? Number(a[3]) : a[3];
                if (cb) cb("O", "preproc_include", "", ln);
                else lines.push("O\tpreproc_include\t\t" + a[3]);
                let name = a[1];
                if (name.startsWith("<")) {
                    if (cb) cb("V", "system_lib_string", "path", ln, name);
                    else lines.push("V\tsystem_lib_string\tpath\t" + a[3] + "\t" + name);
                } else {
                    name = name.replace(/"/g, "");
                    if (cb) {
                        cb("O", "string_literal", "path", ln);
                        cb("V", "string_content", "", ln, name);
                        cb("C", ln);
                    } else {
                        lines.push("O\tstring_literal\tpath\t" + a[3]);
                        lines.push("V\tstring_content\t\t" + a[3] + "\t" + name);
                        lines.push("C\t" + a[3]);
                    }
                }
                if (cb) cb("C", ln);
                else lines.push("C\t" + a[3]);
            } else if (a[0] === "M") {
                const name = a[4] === "1" ? "preproc_function_def" : "preproc_def";
                const ln = cb ? Number(a[3]) : a[3];
                if (cb) {
                    cb("O", name, "", ln);
                    cb("V", "identifier", "name", ln, a[1]);
                    if (a[5]) cb("V", "preproc_arg", "value", ln, a[5]);
                    cb("C", ln);
                } else {
                    lines.push("O\t" + name + "\t\t" + a[3]);
                    lines.push("V\tidentifier\tname\t" + a[3] + "\t" + a[1]);
                    if (a[5]) lines.push("V\tpreproc_arg\tvalue\t" + a[3] + "\t" + a[5]);
                    lines.push("C\t" + a[3]);
                }
            } else if (a[0] === "I") {
                const name = a[1] === "if" ? "preproc_if" : a[1] === "elif" ? "preproc_elif" : "preproc_ifdef";
                const ln = cb ? Number(a[4]) : a[4];
                const role = name === "preproc_ifdef" ? "name" : "condition";
                if (cb) {
                    cb("O", name, "", ln);
                    cb("T", "#" + a[1]);
                    cb("V", "identifier", role, ln, a[2]);
                    cb("C", ln);
                } else {
                    lines.push("O\t" + name + "\t\t" + a[4]);
                    lines.push("T\t#" + a[1]);
                    lines.push("V\tidentifier\t" + role + "\t" + a[4] + "\t" + a[2]);
                    lines.push("C\t" + a[4]);
                }
            }
        }
    }

    evUnit(root, path, lines, cb, onOut) {
        if (cb) {
            cb("S", path);
            cb("O", "translation_unit", "", 1);
            this.evDirectives(lines, cb);
            for (let c = this.NC[root]; c; c = this.NX[c]) this.evWalk(c, "", "", lines, cb, null);
            cb("C", this.evLine(this.N));
            cb("E", this.UNITLINES > 0 ? this.UNITLINES - 1 : 0);
        } else {
            lines.push("S\t" + path);
            lines.push("O\ttranslation_unit\t\t1");
            this.evDirectives(lines, null);
            for (let c = this.NC[root]; c; c = this.NX[c]) this.evWalk(c, "", "", lines, null, onOut);
            lines.push("C\t" + this.evLine(this.N));
            lines.push("E\t" + (this.UNITLINES > 0 ? this.UNITLINES - 1 : 0));
        }
    }

    // ---- Per-file Driver ----

    unitFile(path, onOut, onEvent) {
        this.NP = 0;
        this.ppReset();
        this.NOUT = 0;
        this.LINEADJ = 0;
        this.INCDEPTH = 0;
        this.INCFATAL = 0;
        this.ROW.length = 0;
        this.DIAG.length = 0;
        this.EMIT = 0;
        if (this.PREID) this.ppProcess(this.PREID, false);
        this.EMIT = 1;
        this.LEXN = 0;
        const fid = this.ppLoad(path, false);
        if (!fid) {
            this.failed = 1;
            return { errMsg: "cparse: cannot read " + path + "\n", out: "", diag: "" };
        }
        this.UNITLINES = this.LEXN;
        this.ppProcess(fid, true);
        this.ppRelease(fid);
        const n = this.NOUT;
        this.tokens += n;

        const lines = [];
        if (this.mode === "E") {
            let line = "";
            let last = -1;
            let lf = -1;
            for (let i = 1; i <= n; i++) {
                const t = this.OUT[i];
                const tl = this.tokLine(t);
                const tf = this.tokFid(t);
                if (tl !== last || tf !== lf) {
                    if (line !== "") {
                        lines.push(line);
                        if (onOut && lines.length >= 2048) {
                            onOut(lines.join("\n") + "\n");
                            lines.length = 0;
                        }
                    }
                    line = this.tokText(t);
                    last = tl;
                    lf = tf;
                } else {
                    line += " " + this.tokText(t);
                }
            }
            if (line !== "") lines.push(line);
        } else {
            this.ccStart(n);
            const root = this.ccUnit();
            if (this.mode === "events") this.evUnit(root, path, lines, onEvent || null, onOut || null);
            else if (this.mode === "ast") this.ccDump(root, lines, onOut || null);
            else {
                for (let i = 0; i < this.ROW.length; i++) lines.push(this.ROW[i]);
            }
            this.nodes += this.NN;
            this.perrs += this.NERR;
            if (this.NERR) this.badfiles++;
        }

        let out = "";
        if (onOut) {
            if (lines.length > 0) onOut(lines.join("\n") + "\n");
        } else if (lines.length > 0) {
            out = lines.join("\n") + "\n";
        }
        let diag = "";
        if (!this.suppressDiag && this.DIAG.length > 0) {
            diag = "D\t" + this.DIAG.join("\nD\t") + "\n";
        }
        if (this.E_TT.length > 8192) {
            this.E_TT.length = 1;
            this.E_TM.length = 1;
        }
        if (this.PT.length > 8192) this.PT.length = 1;
        if (this.NK.length > 8192) {
            this.NK.length = 1;
            this.NV.length = 1;
        }
        if (this.eCap > 131072) {
            this.eCap = 16384;
            this.E_TK = new Uint8Array(16384);
            this.E_TS = new Uint8Array(16384);
            this.E_TL = new Int32Array(16384);
            this.E_TF = new Int32Array(16384);
            this.E_TH = new Int32Array(16384);
            this.E_TE = new Int32Array(16384);
        }
        if (this.nCap > 131072) {
            this.nCap = 16384;
            this.NBEG = new Int32Array(16384);
            this.NC = new Int32Array(16384);
            this.NZ = new Int32Array(16384);
            this.NX = new Int32Array(16384);
        }
        if (this.OUT.length > 131072) this.OUT = new Int32Array(16384);
        if (this.PK.length > 131072) {
            this.PK = new Uint8Array(16384);
            if (this.mode === "events") this.MATCH = new Int32Array(16384);
        }
        return { errMsg: "", out, diag };
    }
}

// ============================================================================
// In-process Library API
// ============================================================================

export function parseFileEvents(files, opts, onEvent) {
    const cp = new CParser({
        tu: false,
        incDir: [],
        defs: [],
        undefs: [],
        preFile: "",
        hasFile: "",
        suppressDiag: true,
        ...opts,
        mode: "events",
    });
    const errors = [];
    for (let i = 0; i < files.length; i++) {
        const r = cp.unitFile(files[i], null, onEvent);
        if (r.errMsg) errors.push(r.errMsg);
    }
    return {
        failed: cp.failed,
        errors,
        stats: {
            tokens: cp.tokens,
            nodes: cp.nodes,
            perrs: cp.perrs,
            badfiles: cp.badfiles,
            nmiss: cp.nmiss,
        },
    };
}

// ============================================================================
// Worker entrypoint
// ============================================================================

if (typeof Worker !== "undefined" && Worker.parent) {
    const parent = Worker.parent;
    parent.onmessage = (ev) => {
        const { opts, files, outPath, diagPath } = ev.data;
        const cp = new CParser(opts);
        const outW = new file.FileWriter(outPath, { bufferSize: 262144 });
        const writeOut = (chunk) => outW.write(chunk);
        let diagW = null;
        const errParts = [];
        let ndiag = 0;
        for (let i = 0; i < files.length; i++) {
            const r = cp.unitFile(files[i], writeOut);
            if (r.errMsg) errParts.push(r.errMsg);
            if (r.diag) {
                if (!diagW) diagW = new file.FileWriter(diagPath, { bufferSize: 65536 });
                diagW.write(r.diag);
                ndiag += cp.DIAG.length;
            }
        }
        outW.close();
        if (diagW) diagW.close();
        parent.postMessage({
            hasDiag: diagW !== null,
            err: errParts.join(""),
            ndiag,
            failed: cp.failed,
            stats: [cp.tokens, cp.nodes, cp.perrs, cp.badfiles, cp.nmiss]
        });
        parent.onmessage = null;
    };
} else if (typeof scriptArgs !== "undefined" && scriptArgs[0] && scriptArgs[0].endsWith("cparse.js")) {
    main().then((rc) => sys.exit(rc));
}

// ============================================================================
// CLI & Parallel Coordinator
// ============================================================================

function usage() {
    const msg = "usage: ./dynajs tools/cparse.js [-E|--ast|--symbols|--events] [--list FILE] [--tu] [-I DIR] [-D NAME[=V]] [-U NAME] [--predefine FILE] [--has FILE] [-j N] [-o OUT] [--stats] FILE|DIR...\n";
    console.error(msg.trimEnd());
    sys.exit(2);
}

function collect(path, files, sizes, state) {
    let st;
    try { st = file.stat(path); } catch {
        console.error("cparse: no such file " + path);
        state.failed = 1;
        return;
    }
    if (!st.isDir) {
        files.push(path);
        sizes.push(st.size);
        return;
    }
    const found = [];
    const stack = [path.endsWith("/") && path.length > 1 ? path.slice(0, -1) : path];
    while (stack.length > 0) {
        const dir = stack.pop();
        let entries;
        try { entries = file.readDir(dir); } catch {
            console.error("cparse: cannot read dir " + dir);
            state.failed = 1;
            continue;
        }
        for (let i = 0; i < entries.length; i++) {
            const e = entries[i];
            const full = dir + "/" + e.name;
            if (e.isDir) stack.push(full);
            else if (e.isFile && (e.name.endsWith(".c") || e.name.endsWith(".h"))) found.push(full);
        }
    }
    found.sort((a, b) => (a < b ? -1 : a > b ? 1 : 0));
    for (let i = 0; i < found.length; i++) {
        let sz = 0;
        try { sz = file.stat(found[i]).size; } catch { sz = 0; }
        files.push(found[i]);
        sizes.push(sz);
    }
}

function filterFragments(files, sizes) {
    const reFragFile = /\.inc(?:\.[ch])?$/;
    let hasCand = false;
    for (let i = 0; i < files.length; i++) {
        if (reFragFile.test(files[i])) { hasCand = true; break; }
    }
    if (!hasCand) return;
    const seen = new Set();
    const reInc = /^[ \t]*#[ \t]*include[ \t]*"([^"]*\.inc(?:\.[ch])?)"/gm;
    for (let i = 0; i < files.length; i++) {
        let s;
        try { s = file.readFile(files[i]); } catch { continue; }
        if (s.indexOf(".inc") < 0) continue;
        reInc.lastIndex = 0;
        let m;
        while ((m = reInc.exec(s)) !== null) {
            const p = m[1];
            const sl = p.lastIndexOf("/");
            seen.add(sl >= 0 ? p.slice(sl + 1) : p);
        }
    }
    if (seen.size === 0) return;
    let j = 0;
    for (let i = 0; i < files.length; i++) {
        const f = files[i];
        const sl = f.lastIndexOf("/");
        const base = sl >= 0 ? f.slice(sl + 1) : f;
        if (seen.has(base)) continue;
        files[j] = f;
        sizes[j] = sizes[i];
        j++;
    }
    files.length = j;
    sizes.length = j;
}

function copyFileToWriter(dstWriter, srcPath, buf) {
    const r = new file.FileReader(srcPath, { bufferSize: buf.length });
    let n;
    while ((n = r.readInto(buf)) > 0) {
        dstWriter.write(n === buf.length ? buf : buf.subarray(0, n));
    }
    r.close();
}

async function copyFileToStream(streamWriter, srcPath, buf) {
    const r = new file.FileReader(srcPath, { bufferSize: buf.length });
    let n;
    while ((n = r.readInto(buf)) > 0) {
        await streamWriter.write(n === buf.length ? buf : buf.subarray(0, n));
    }
    r.close();
}

async function writeStream(stream, text) {
    if (!text) return;
    const w = stream.getWriter();
    await w.write(text);
    w.releaseLock();
}

async function main() {
    const argv = scriptArgs;
    let mode = "symbols";
    let listPath = "";
    let tu = false;
    const incDir = [];
    const defs = [];
    const undefs = [];
    let preFile = "";
    let hasFile = "";
    let jobs = 0;
    let outPath = "";
    let stats = false;
    const positional = [];

    for (let i = 1; i < argv.length; i++) {
        const a = argv[i];
        if (a === "-E") mode = "E";
        else if (a === "--ast") mode = "ast";
        else if (a === "--symbols") mode = "symbols";
        else if (a === "--events") mode = "events";
        else if (a === "--list") listPath = argv[++i];
        else if (a === "--tu") tu = true;
        else if (a === "-I") incDir.push(argv[++i]);
        else if (a.startsWith("-I") && a.length > 2) incDir.push(a.slice(2));
        else if (a === "-D") defs.push(argv[++i]);
        else if (a.startsWith("-D") && a.length > 2) defs.push(a.slice(2));
        else if (a === "-U") undefs.push(argv[++i]);
        else if (a.startsWith("-U") && a.length > 2) undefs.push(a.slice(2));
        else if (a === "--predefine") preFile = argv[++i];
        else if (a === "--has") hasFile = argv[++i];
        else if (a === "-j") jobs = parseInt(argv[++i], 10);
        else if (a.startsWith("-j") && a.length > 2) jobs = parseInt(a.slice(2), 10);
        else if (a === "-o") outPath = argv[++i];
        else if (a === "--stats") stats = true;
        else if (a.startsWith("-")) usage();
        else positional.push(a);
    }

    const opts = { mode, tu, incDir, defs, undefs, preFile, hasFile, suppressDiag: false };

    // Streaming --events --list mode
    if (mode === "events" && listPath !== "") {
        if (defs.length > 0 || undefs.length > 0) {
            console.error("cparse: --list takes --predefine, not -D/-U");
            return 2;
        }
        opts.suppressDiag = true;
        let listText;
        try { listText = file.readFile(listPath); } catch {
            console.error("cparse: cannot read " + listPath);
            return 1;
        }
        const cp = new CParser(opts);
        const w = sys.stdout().getWriter();
        const listLines = listText.split("\n");
        for (let i = 0; i < listLines.length; i++) {
            const p = listLines[i];
            if (!p) continue;
            const r = cp.unitFile(p);
            if (r.errMsg) await writeStream(sys.stderr(), r.errMsg);
            if (r.out) await w.write(r.out);
        }
        await w.close();
        return cp.failed;
    }

    if (positional.length === 0) usage();

    const t0 = performance.now();
    const files = [];
    const sizes = [];
    const state = { failed: 0 };
    for (let i = 0; i < positional.length; i++) collect(positional[i], files, sizes, state);
    filterFragments(files, sizes);
    if (files.length === 0) return 1;

    if (jobs <= 0 || Number.isNaN(jobs)) {
        jobs = files.length === 1 ? 1 : Math.max(1, sys.cpuInfo().threads || 1);
    }
    if (jobs > files.length) jobs = files.length;

    let rc = state.failed;
    let ndiag = 0;
    const S = [0, 0, 0, 0, 0];
    let outWriter = null;
    let diagWriter = null;
    const stdoutW = outPath === "" ? sys.stdout().getWriter() : null;
    const stderrW = outPath === "" ? sys.stderr().getWriter() : null;

    const writeErr = async (text) => {
        if (!text) return;
        if (stderrW) await stderrW.write(text);
        else await writeStream(sys.stderr(), text);
    };
    const writeDiag = async (text) => {
        if (!text) return;
        if (outPath !== "") {
            if (!diagWriter) diagWriter = new file.FileWriter(outPath + ".diag", { bufferSize: 65536 });
            diagWriter.write(text);
        } else {
            await stderrW.write(text);
        }
    };

    if (jobs === 1) {
        if (outPath !== "") outWriter = new file.FileWriter(outPath, { bufferSize: 262144 });
        const cp = new CParser(opts);
        const onOut = outWriter ? (chunk) => outWriter.write(chunk) : null;
        for (let i = 0; i < files.length; i++) {
            const r = cp.unitFile(files[i], onOut);
            if (r.errMsg) await writeErr(r.errMsg);
            if (!onOut && r.out) await stdoutW.write(r.out);
            if (r.diag) {
                ndiag += cp.DIAG.length;
                await writeDiag(r.diag);
            }
        }
        if (cp.failed) rc = 1;
        S[0] = cp.tokens; S[1] = cp.nodes; S[2] = cp.perrs; S[3] = cp.badfiles; S[4] = cp.nmiss;
    } else {
        // Partition files into contiguous size-balanced chunks for cache locality and deterministic order
        let total = 0;
        for (let i = 0; i < files.length; i++) total += sizes[i] + 4000;
        const chunks = [];
        let cur = [];
        let sum = 0;
        let k = 1;
        for (let i = 0; i < files.length; i++) {
            const w = sizes[i] + 4000;
            const target = (total * k) / jobs;
            if (cur.length > 0 && k < jobs && sum + w - target > target - sum) {
                chunks.push(cur);
                cur = [files[i]];
                k++;
            } else {
                cur.push(files[i]);
            }
            sum += w;
        }
        if (cur.length > 0) chunks.push(cur);
        jobs = chunks.length;

        const partPrefix = outPath !== ""
            ? outPath
            : `${file.Path.temp().toString()}/cparse-${sys.pid()}-${Date.now()}`;
        const partOut = new Array(jobs);
        const partDiag = new Array(jobs);
        for (let idx = 0; idx < jobs; idx++) {
            partOut[idx] = `${partPrefix}.part.${idx}`;
            partDiag[idx] = `${partPrefix}.diag.part.${idx}`;
        }

        const selfPath = scriptArgs[0] || "tools/cparse.js";
        const results = new Array(jobs);
        try {
            const promises = [];
            for (let idx = 0; idx < jobs; idx++) {
                promises.push(new Promise((resolve) => {
                    const w = new Worker(selfPath);
                    w.onmessage = (ev) => {
                        results[idx] = ev.data;
                        w.onmessage = null;
                        resolve();
                    };
                    w.postMessage({
                        opts,
                        files: chunks[idx],
                        outPath: partOut[idx],
                        diagPath: partDiag[idx]
                    });
                }));
            }
            await Promise.all(promises);

            const copyBuf = new Uint8Array(262144);
            if (outPath !== "") {
                if (jobs > 0) {
                    file.rename(partOut[0], outPath);
                    partOut[0] = "";
                }
                if (jobs > 1) {
                    outWriter = new file.FileWriter(outPath, { append: true, bufferSize: 262144 });
                    for (let idx = 1; idx < jobs; idx++) {
                        copyFileToWriter(outWriter, partOut[idx], copyBuf);
                    }
                }
            } else {
                for (let idx = 0; idx < jobs; idx++) {
                    await copyFileToStream(stdoutW, partOut[idx], copyBuf);
                }
            }

            for (let idx = 0; idx < jobs; idx++) {
                const r = results[idx];
                if (r.failed) rc = 1;
                if (r.err) await writeErr(r.err);
                if (r.hasDiag) {
                    if (outPath !== "") {
                        if (!diagWriter) diagWriter = new file.FileWriter(outPath + ".diag", { bufferSize: 65536 });
                        copyFileToWriter(diagWriter, partDiag[idx], copyBuf);
                    } else {
                        await copyFileToStream(stderrW, partDiag[idx], copyBuf);
                    }
                }
                ndiag += r.ndiag;
                for (let j = 0; j < 5; j++) S[j] += r.stats[j];
            }
        } finally {
            for (let idx = 0; idx < jobs; idx++) {
                if (partOut[idx]) { try { file.remove(partOut[idx]); } catch { /* ignore */ } }
                if (partDiag[idx]) { try { file.remove(partDiag[idx]); } catch { /* ignore */ } }
            }
        }
    }

    if (outWriter) outWriter.close();
    if (diagWriter) diagWriter.close();
    if (stdoutW) await stdoutW.close();
    if (stderrW) await stderrW.close();

    if (stats) {
        const secs = ((performance.now() - t0) / 1000).toFixed(2);
        console.error(
            `files=${files.length} jobs=${jobs} tokens=${S[0]} nodes=${S[1]} parse_errors=${S[2]} files_with_errors=${S[3]} missing_includes=${S[4]} diagnostics=${ndiag} secs=${secs}`
        );
    }
    return rc;
}
