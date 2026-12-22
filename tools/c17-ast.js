// Usage: import { parseC17, AST_KINDS } from "./c17-ast.js"; (library module for C17 AST scanning)
// C17 structural lexer & AST builder backed by dyna:mmapds SyntaxTree (preorder SoA in C)
// and dyna:mmapds Interner. Replaces fragile regex/Gawk line scanners with real tree queries.

import { Interner } from "dyna:mmapds";
import { SyntaxTree } from "dyna:mmapds";

export const AST_KINDS = [
    "TU",
    "FuncDef",
    "StructDef",
    "ForStmt",
    "WhileStmt",
    "DoStmt",
    "IfStmt",
    "SwitchStmt",
    "Block",
    "CallExpr",
    "AllocCall",
    "FreeCall",
    "LibmCall",
    "AssignExpr",
    "DivModExpr",
    "SubscriptExpr",
    "CondExpr",
    "IdentRef",
    "CondRef",
    "IndirectCall",
];

export const K = Object.fromEntries(AST_KINDS.map((name, idx) => [name, idx]));

const ALLOC_FNS = new Set(["malloc", "calloc", "realloc", "strdup", "strndup", "js_malloc", "js_mallocz", "js_realloc", "js_strdup", "aligned_alloc"]);
const FREE_FNS = new Set(["free", "js_free", "js_free_rt"]);
const LIBM_FNS = new Set([
    "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "sinh", "cosh", "tanh",
    "exp", "exp2", "expm1", "log", "log2", "log10", "log1p", "pow", "cbrt", "hypot",
    "erf", "erfc", "lgamma", "tgamma", "llround", "lround", "round", "floor", "ceil", "trunc", "fmod", "remainder",
    "sinf", "cosf", "tanf", "atan2f", "expf", "logf", "powf", "floorf", "ceilf", "roundf", "fmodf",
]);
const C_KEYWORDS = new Set([
    "if", "else", "for", "while", "do", "switch", "case", "default", "break", "continue", "return", "goto",
    "struct", "union", "enum", "typedef", "sizeof", "_Alignof", "static", "inline", "extern", "const", "volatile",
    "restrict", "__restrict__", "unsigned", "signed", "void", "char", "short", "int", "long", "float", "double",
    "size_t", "ptrdiff_t", "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t",
    "uintptr_t", "intptr_t", "bool", "_Bool", "NULL", "true", "false", "auto", "register", "_Atomic",
]);

// Token types: 1=ident, 2=num, 3=str/char, 4=punct
export function tokenizeC17(src) {
    const n = src.length;
    const tType = [];
    const tText = [];
    const tLine = [];
    let i = 0;
    let line = 1;
    while (i < n) {
        const c = src.charCodeAt(i);
        if (c === 10) { line++; i++; continue; }
        if (c <= 32) { i++; continue; }
        // Line comment
        if (c === 47 && i + 1 < n && src.charCodeAt(i + 1) === 47) {
            i += 2;
            while (i < n && src.charCodeAt(i) !== 10) i++;
            continue;
        }
        // Block comment
        if (c === 47 && i + 1 < n && src.charCodeAt(i + 1) === 42) {
            i += 2;
            while (i + 1 < n && !(src.charCodeAt(i) === 42 && src.charCodeAt(i + 1) === 47)) {
                if (src.charCodeAt(i) === 10) line++;
                i++;
            }
            i = Math.min(n, i + 2);
            continue;
        }
        // Preprocessor line
        if (c === 35) {
            i++;
            while (i < n) {
                const cc = src.charCodeAt(i);
                if (cc === 92 && i + 1 < n && src.charCodeAt(i + 1) === 10) { line++; i += 2; continue; }
                if (cc === 10) { line++; i++; break; }
                i++;
            }
            continue;
        }
        // String or char literal
        if (c === 34 || c === 39) {
            const q = c;
            const sl = line;
            i++;
            while (i < n) {
                const cc = src.charCodeAt(i);
                if (cc === 92) { i += 2; continue; }
                if (cc === 10) line++;
                if (cc === q) { i++; break; }
                i++;
            }
            tType.push(3); tText.push(q === 34 ? '""' : "''"); tLine.push(sl);
            continue;
        }
        // Identifier
        if ((c >= 65 && c <= 90) || (c >= 97 && c <= 122) || c === 95) {
            const s = i++;
            while (i < n) {
                const cc = src.charCodeAt(i);
                if ((cc >= 65 && cc <= 90) || (cc >= 97 && cc <= 122) || (cc >= 48 && cc <= 57) || cc === 95) i++;
                else break;
            }
            tType.push(1); tText.push(src.slice(s, i)); tLine.push(line);
            continue;
        }
        // Number
        if (c >= 48 && c <= 57) {
            const s = i++;
            while (i < n) {
                const cc = src.charCodeAt(i);
                if ((cc >= 48 && cc <= 57) || (cc >= 65 && cc <= 90) || (cc >= 97 && cc <= 122) || cc === 46 || cc === 95) i++;
                else break;
            }
            tType.push(2); tText.push(src.slice(s, i)); tLine.push(line);
            continue;
        }
        // 2-char operators
        const c2 = i + 1 < n ? src.slice(i, i + 2) : "";
        if (c2 === "==" || c2 === "!=" || c2 === "<=" || c2 === ">=" || c2 === "&&" || c2 === "||"
            || c2 === "++" || c2 === "--" || c2 === "+=" || c2 === "-=" || c2 === "*=" || c2 === "/="
            || c2 === "%=" || c2 === "&=" || c2 === "|=" || c2 === "^=" || c2 === "->" || c2 === "<<" || c2 === ">>") {
            tType.push(4); tText.push(c2); tLine.push(line);
            i += 2;
            continue;
        }
        tType.push(4); tText.push(src[i]); tLine.push(line);
        i++;
    }
    return { tType, tText, tLine, count: tType.length };
}

export function parseC17ToSyntaxTree(src, interner) {
    const sym = interner || new Interner();
    const { tType, tText, tLine, count } = tokenizeC17(src);

    const parent = [];
    const kind = [];
    const tok = [];
    const tokEnd = [];
    const value = [];

    function addNode(par, k, startTok, endTok, val = 0) {
        const id = parent.length;
        parent.push(par >>> 0);
        kind.push(k);
        tok.push(startTok >>> 0);
        tokEnd.push(endTok >>> 0);
        value.push(val >>> 0);
        return id;
    }

    const rootId = addNode(0xFFFFFFFF, K.TU, 0, count, 0);

    function findMatching(pos, openCh, closeCh) {
        let depth = 0;
        for (let i = pos; i < count; i++) {
            const s = tText[i];
            if (s === openCh) depth++;
            else if (s === closeCh) {
                depth--;
                if (depth === 0) return i;
            }
        }
        return count - 1;
    }

    function scanExprRange(par, lo, hi, isCondition) {
        for (let i = lo; i < hi; i++) {
            const tt = tType[i];
            const s = tText[i];
            if (tt === 1) {
                if (C_KEYWORDS.has(s)) continue;
                const symId = sym.intern(s);
                const next = i + 1 < hi ? tText[i + 1] : "";
                const prev = i > lo ? tText[i - 1] : "";
                if (next === "(") {
                    const ck = ALLOC_FNS.has(s) ? K.AllocCall
                        : FREE_FNS.has(s) ? K.FreeCall
                        : LIBM_FNS.has(s) ? K.LibmCall
                        : K.CallExpr;
                    const closeP = findMatching(i + 1, "(", ")");
                    const callNode = addNode(par, ck, i, Math.min(hi, closeP + 1), symId);
                    scanExprRange(callNode, i + 2, Math.min(hi, closeP), false);
                    i = Math.min(hi - 1, closeP);
                    continue;
                }
                if (next === "=" || next === "+=" || next === "-=" || next === "*=" || next === "/="
                    || next === "%=" || next === "&=" || next === "|=" || next === "^=" || next === "++" || next === "--") {
                    addNode(par, K.AssignExpr, i, i + 2, symId);
                } else if (prev === "++" || prev === "--") {
                    addNode(par, K.AssignExpr, i - 1, i + 1, symId);
                } else if (prev !== "." && prev !== "->") {
                    addNode(par, isCondition ? K.CondRef : K.IdentRef, i, i + 1, symId);
                }
                if (next === "[") {
                    const closeB = findMatching(i + 1, "[", "]");
                    const sub = addNode(par, K.SubscriptExpr, i, Math.min(hi, closeB + 1), symId);
                    scanExprRange(sub, i + 2, Math.min(hi, closeB), false);
                }
            } else if (tt === 4) {
                if ((s === "/" || s === "%") && i + 1 < hi) {
                    const rhs = tText[i + 1];
                    const rhsType = tType[i + 1];
                    const rhsVal = rhsType === 2 ? sym.intern(rhs) : 0;
                    addNode(par, K.DivModExpr, i, i + 2, (s === "%" ? 0x80000000 : 0) | (rhsVal & 0x7FFFFFFF));
                } else if (s === "(" && i > lo && tText[i - 1] === ")") {
                    addNode(par, K.IndirectCall, i - 1, i + 1, 0);
                }
            }
        }
    }

    function parseStmt(par, pos, limit) {
        if (pos >= limit) return limit;
        const s = tText[pos];
        if (s === "{") {
            const endB = Math.min(limit - 1, findMatching(pos, "{", "}"));
            const blk = addNode(par, K.Block, pos, endB + 1, 0);
            parseRange(blk, pos + 1, endB);
            return endB + 1;
        }
        if (s === "for" && pos + 1 < limit && tText[pos + 1] === "(") {
            const closeP = Math.min(limit - 1, findMatching(pos + 1, "(", ")"));
            const node = addNode(par, K.ForStmt, pos, closeP + 1, 0);
            scanExprRange(node, pos + 2, closeP, false);
            const nextPos = parseStmt(node, closeP + 1, limit);
            tokEnd[node] = nextPos >>> 0;
            return nextPos;
        }
        if (s === "while" && pos + 1 < limit && tText[pos + 1] === "(") {
            const closeP = Math.min(limit - 1, findMatching(pos + 1, "(", ")"));
            const node = addNode(par, K.WhileStmt, pos, closeP + 1, 0);
            scanExprRange(node, pos + 2, closeP, false);
            const nextPos = parseStmt(node, closeP + 1, limit);
            tokEnd[node] = nextPos >>> 0;
            return nextPos;
        }
        if (s === "do") {
            const node = addNode(par, K.DoStmt, pos, pos + 1, 0);
            let cur = parseStmt(node, pos + 1, limit);
            if (cur < limit && tText[cur] === "while" && cur + 1 < limit && tText[cur + 1] === "(") {
                const closeP = Math.min(limit - 1, findMatching(cur + 1, "(", ")"));
                scanExprRange(node, cur + 2, closeP, false);
                cur = closeP + 1;
                if (cur < limit && tText[cur] === ";") cur++;
            }
            tokEnd[node] = cur >>> 0;
            return cur;
        }
        if (s === "if" && pos + 1 < limit && tText[pos + 1] === "(") {
            const closeP = Math.min(limit - 1, findMatching(pos + 1, "(", ")"));
            const node = addNode(par, K.IfStmt, pos, closeP + 1, 0);
            const cond = addNode(node, K.CondExpr, pos + 2, closeP, 0);
            scanExprRange(cond, pos + 2, closeP, true);
            let cur = parseStmt(node, closeP + 1, limit);
            if (cur < limit && tText[cur] === "else") {
                cur = parseStmt(node, cur + 1, limit);
            }
            tokEnd[node] = cur >>> 0;
            return cur;
        }
        if (s === "switch" && pos + 1 < limit && tText[pos + 1] === "(") {
            const closeP = Math.min(limit - 1, findMatching(pos + 1, "(", ")"));
            const node = addNode(par, K.SwitchStmt, pos, closeP + 1, 0);
            const cond = addNode(node, K.CondExpr, pos + 2, closeP, 0);
            scanExprRange(cond, pos + 2, closeP, true);
            const nextPos = parseStmt(node, closeP + 1, limit);
            tokEnd[node] = nextPos >>> 0;
            return nextPos;
        }
        // Simple statement up to ';'
        let cur = pos;
        let paren = 0;
        while (cur < limit) {
            const tk = tText[cur];
            if (tk === "(") paren++;
            else if (tk === ")") { if (paren > 0) paren--; }
            else if (tk === ";" && paren === 0) { cur++; break; }
            else if (tk === "}" && paren === 0) { break; }
            cur++;
        }
        scanExprRange(par, pos, cur, false);
        return cur > pos ? cur : pos + 1;
    }

    function parseRange(par, lo, hi) {
        let i = lo;
        while (i < hi) {
            i = parseStmt(par, i, hi);
        }
    }

    // Top-level scan for FuncDef and StructDef
    let i = 0;
    while (i < count) {
        if ((tText[i] === "struct" || tText[i] === "union") && i + 1 < count) {
            let j = i + 1;
            let sname = "<anon>";
            if (tType[j] === 1) { sname = tText[j]; j++; }
            if (j < count && tText[j] === "{") {
                const endB = findMatching(j, "{", "}");
                addNode(rootId, K.StructDef, i, endB + 1, sym.intern(sname));
                i = endB + 1;
                continue;
            }
        }
        // Function definition heuristic: ident ( ... ) { ... } at file scope
        if (tType[i] === 1 && !C_KEYWORDS.has(tText[i]) && i + 1 < count && tText[i + 1] === "(") {
            const closeP = findMatching(i + 1, "(", ")");
            if (closeP + 1 < count && tText[closeP + 1] === "{") {
                const endB = findMatching(closeP + 1, "{", "}");
                const fnId = addNode(rootId, K.FuncDef, i, endB + 1, sym.intern(tText[i]));
                parseRange(fnId, closeP + 2, endB);
                i = endB + 1;
                continue;
            }
        }
        if (tText[i] === "{") {
            const endB = findMatching(i, "{", "}");
            i = endB + 1;
            continue;
        }
        i++;
    }

    const tree = SyntaxTree.fromParents({
        columns: {
            parent: new Uint32Array(parent),
            kind: new Uint16Array(kind),
            tok: new Uint32Array(tok),
            tokEnd: new Uint32Array(tokEnd),
            value: new Uint32Array(value),
        },
        kinds: AST_KINDS,
    });

    return { tree, tLine, tText, tType, sym };
}
