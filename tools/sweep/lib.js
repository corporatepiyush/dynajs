// library: imported by tools/sweep.js
// String, character, comment-masking, and C function-splitting helpers.

export const WORD_LUT = new Uint8Array(128);
for (let c = 48; c <= 57; c++) WORD_LUT[c] = 1; // 0-9
for (let c = 65; c <= 90; c++) WORD_LUT[c] = 1; // A-Z
for (let c = 97; c <= 122; c++) WORD_LUT[c] = 1; // a-z
WORD_LUT[95] = 1; // _

export const WORD_STR = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_";

export function isWordCode(code) {
    return code < 128 && WORD_LUT[code] === 1;
}

export function iw(c) {
    return c.length > 0 && isWordCode(c.charCodeAt(0));
}

export function inSet(c, set) {
    return c.length > 0 && set.indexOf(c) !== -1;
}

export function pc(s, p) {
    return p > 0 ? s[p - 1] : "";
}

export function ch(s, p) {
    return p >= 0 && p < s.length ? s[p] : "";
}

export function wb(s, p) {
    return p <= 0 || !isWordCode(s.charCodeAt(p - 1));
}

export function we(s, p) {
    return p >= s.length || !isWordCode(s.charCodeAt(p));
}

export function trim(s) {
    return s.trim();
}

const RE_ESC = /[.*+?^${}()|[\]\\]/g;
export function ereEsc(s) {
    return s.replace(RE_ESC, "\\$&");
}

export function u16len(s) {
    return s.length;
}

export function u16head(s, n) {
    if (n <= 0) return "";
    if (s.length <= n) return s;
    const c = s.charCodeAt(n - 1);
    if (c >= 0xd800 && c <= 0xdbff) {
        const next = s.charCodeAt(n);
        if (next >= 0xdc00 && next <= 0xdfff) return s.slice(0, n - 1);
    }
    return s.slice(0, n);
}

export function win(s, from, n) {
    if (from < 0 || from >= s.length) return "";
    return u16head(s.slice(from, from + n + 2), n);
}

export function utf8ByteLen(s) {
    let bytes = 0;
    for (let i = 0; i < s.length; i++) {
        const c = s.charCodeAt(i);
        if (c < 0x80) bytes += 1;
        else if (c < 0x800) bytes += 2;
        else if (c >= 0xd800 && c <= 0xdbff && i + 1 < s.length) {
            const c2 = s.charCodeAt(i + 1);
            if (c2 >= 0xdc00 && c2 <= 0xdfff) {
                bytes += 4;
                i++;
            } else {
                bytes += 3;
            }
        } else {
            bytes += 3;
        }
    }
    return bytes;
}

const RE_WS_RUN = /\s+/g;
export function normSnip(s) {
    return u16head(s.replace(RE_WS_RUN, " ").trim(), 200);
}

export function scan(s, re) {
    const pos = [];
    const match = [];
    if (!s) return { pos, match, n: 0 };
    re.lastIndex = 0;
    let m;
    while ((m = re.exec(s)) !== null) {
        pos.push(m.index);
        match.push(m[0]);
        if (m[0].length === 0) re.lastIndex++;
    }
    return { pos, match, n: pos.length };
}

export function linesOf(s) {
    const lines = s.split("\n");
    const n = lines.length;
    const starts = new Int32Array(n);
    let off = 0;
    for (let i = 0; i < n; i++) {
        starts[i] = off;
        off += lines[i].length + 1;
    }
    return { lines, starts, n };
}

export function lineAt(starts, off) {
    let lo = 0;
    let hi = starts.length - 1;
    while (lo < hi) {
        const m = (lo + hi + 1) >> 1;
        if (starts[m] <= off) lo = m;
        else hi = m - 1;
    }
    return lo + 1; // 1-based line number
}

const RE_NON_NL = /[^\n]+/g;
const RE_MASK = /\/\/[^\n]*|\/\*[\s\S]*?(?:\*\/|$)|"(?:\\(?:\n+|[\s\S])|[^"\\\n])*(")?|'(?:\\(?:\n+|[\s\S])|[^'\\\n])*(')?/g;

function blankSeg(seg, units) {
    if (!seg) return "";
    const len = units ? seg.length : utf8ByteLen(seg);
    return " ".repeat(len);
}

function blankNl(seg, units) {
    if (!seg) return "";
    if (seg.indexOf("\n") === -1) return blankSeg(seg, units);
    return seg.replace(RE_NON_NL, (x) => blankSeg(x, units));
}

// Single-pass C/JS comment and string-literal masker (native C regex scan).
// Replaces comments with spaces (preserving newlines) and string/char interiors with spaces.
export function mask(s, units = 1) {
    if (s.indexOf("/") === -1 && s.indexOf('"') === -1 && s.indexOf("'") === -1) return s;
    return s.replace(RE_MASK, (tok, q1, q2) => {
        if (tok.charCodeAt(0) === 47) return blankNl(tok, units);
        if (q1 || q2) return tok[0] + blankNl(tok.slice(1, -1), units) + tok[0];
        return tok[0] + blankNl(tok.slice(1), units);
    });
}

export function parenEnd(s, i) {
    let d = 0;
    for (let k = i; k < s.length; k++) {
        const c = s.charCodeAt(k);
        if (c === 40) d++; // '('
        else if (c === 41) { // ')'
            if (--d === 0) return k;
        }
    }
    return -1;
}

export function closeParen(s, i) {
    let d = 0;
    for (let k = i; k < s.length; k++) {
        const c = s.charCodeAt(k);
        if (c === 40) d++; // '('
        else if (c === 41) { // ')'
            if (--d === 0) return k;
        } else if ((c === 59 || c === 123 || c === 125) && d <= 1) { // ';', '{', '}'
            return -1;
        }
    }
    return -1;
}

export function braceEnd(s, i) {
    let d = 0;
    for (let k = i; k < s.length; k++) {
        const c = s.charCodeAt(k);
        if (c === 123) d++; // '{'
        else if (c === 125) { // '}'
            if (--d === 0) return k;
        }
    }
    return -1;
}

const RE_HDR_KW = /^(if|for|while|switch|return|sizeof)$/;

function isSpaceCode(c) {
    return c === 32 || c === 9 || c === 10 || c === 13 || c === 12 || c === 11;
}

function fnHeader(code, from, to) {
    let end = to - 1;
    while (end >= from && isSpaceCode(code.charCodeAt(end))) end--;
    if (end < from || code.charCodeAt(end) !== 41) return null; // must end with ')'

    // Skip any trailing __attribute__((...)) clauses
    while (end >= from && code.charCodeAt(end) === 41) {
        let d = 0;
        let open = -1;
        for (let k = end; k >= from; k--) {
            const c = code.charCodeAt(k);
            if (c === 41) d++;
            else if (c === 40 && --d === 0) { open = k; break; }
        }
        if (open === -1) return null;
        let p = open - 1;
        while (p >= from && isSpaceCode(code.charCodeAt(p))) p--;
        let ns = p;
        while (ns >= from && isWordCode(code.charCodeAt(ns))) ns--;
        ns++;
        const word = code.slice(ns, p + 1);
        if (word === "__attribute__") {
            end = ns - 1;
            while (end >= from && isSpaceCode(code.charCodeAt(end))) end--;
            continue;
        }
        if (!word) return null;
        const c0 = word.charCodeAt(0);
        if (c0 >= 48 && c0 <= 57) return null; // cannot start with digit
        if (RE_HDR_KW.test(word)) return null;
        const params = code.slice(open + 1, end);
        // Trim leading/trailing whitespace for hdr without allocating full slice first
        let hStart = from;
        while (hStart < to && isSpaceCode(code.charCodeAt(hStart))) hStart++;
        let hEnd = to;
        while (hEnd > hStart && isSpaceCode(code.charCodeAt(hEnd - 1))) hEnd--;
        return { name: word, params, hdr: code.slice(hStart, hEnd) };
    }
    return null;
}

const RE_TOP_BS = /[{};]/g;
const RE_BRACES = /[{}]/g;

export function splitFns(code) {
    const fns = [];
    let lastTop = 0;
    let pos = 0;
    const len = code.length;
    while (pos < len) {
        RE_TOP_BS.lastIndex = pos;
        const m = RE_TOP_BS.exec(code);
        if (!m) break;
        const i = m.index;
        if (code.charCodeAt(i) !== 123) { // ';' or stray top-level '}'
            lastTop = i + 1;
            pos = i + 1;
            continue;
        }
        // '{' at top level
        const h = fnHeader(code, lastTop, i);
        let depth = 1;
        let close = -1;
        RE_BRACES.lastIndex = i + 1;
        let bm;
        while ((bm = RE_BRACES.exec(code)) !== null) {
            if (code.charCodeAt(bm.index) === 123) depth++;
            else if (--depth === 0) { close = bm.index; break; }
        }
        if (close === -1) break;
        if (h) fns.push({ name: h.name, open: i, close, params: h.params, hdr: h.hdr });
        lastTop = close + 1;
        pos = close + 1;
    }
    return fns;
}
