// tools/js/check-no-comments.js: the port of tools/check-no-comments.py (deleted); its output was proven identical, apart from naming itself
// Owner directive (12-12): engine C sources (src/**/*.c, *.h, *.inc.c) carry only one-line comments: a comment alone on its line, at most 120 characters.
//
// Scans with a small C lexer (string and character literals are skipped, so "http://x" and '/' are not comments) and
// prints every file:line that opens a // or /* comment.  Before scanning it runs a self-test that plants a comment of
// each kind (and the literal look-alikes) in a scratch file and proves the lexer reports exactly the planted ones: a
// checker that cannot fail proves nothing.
// Also allowed (CLAUDE.md rule 1): public src/core/**/*.h headers are the plain-C API any C project reuses, so a /* */ doc
// comment of at most two lines, at column 0, directly above a declaration. Trailing and multi-line comments stay banned.
//
//     ./dynajs tools/js/check-no-comments.js [ROOT]      exit 0 when clean, 1 with a list when not, 2 when the self-test fails
import { walk, join, exists, relpath, readText, Out } from "./pyshim.js";
import * as sys from "dyna:sys";

function countNl(text, a, b) {
    let n = 0;
    for (let k = text.indexOf("\n", a); k >= 0 && k < b; k = text.indexOf("\n", k + 1)) n++;
    return n;
}

export function commentLines(text) {
    return commentSpans(text).map((s) => s.line);
}

export function commentSpans(text) {
    const out = [];
    let i = 0, line = 1;
    const n = text.length;
    while (i < n) {
        const c = text[i];
        if (c === "\n") {
            line++;
            i++;
        } else if (c === '"' || c === "'") {
            const q = c;
            i++;
            while (i < n && text[i] !== q && text[i] !== "\n") {
                if (text[i] === "\\") i++;
                i++;
            }
            i++;
        } else if (text.startsWith("//", i) || text.startsWith("/*", i)) {
            const col0 = i === 0 || text[i - 1] === "\n";
            if (text.startsWith("//", i)) {
                out.push({ line, block: false, lines: 1, col0, own: false, solo: soloBefore(text, i) && !text.slice(i, text.indexOf("\n", i) < 0 ? n : text.indexOf("\n", i)).includes("\r\r"), len: lineLen(text, i) });
                while (i < n && text[i] !== "\n") i++;
            } else {
                let j = text.indexOf("*/", i + 2);
                j = j < 0 ? n : j + 2;
                const nl = countNl(text, i, j);
                const own = j + 1 < n && text[j] === "\n" && text[j + 1] !== "\n" && text[j + 1] !== "/";
                out.push({ line, block: true, lines: nl + 1, col0, own, solo: nl === 0 && soloBefore(text, i) && soloAfter(text, j), len: j - i });
                line += nl;
                i = j;
            }
        } else i++;
    }
    return out;
}

function soloBefore(text, i) {
    let k = i - 1;
    while (k >= 0 && (text[k] === " " || text[k] === "\t")) k--;
    return k < 0 || text[k] === "\n";
}

function soloAfter(text, j) {
    while (j < text.length && (text[j] === " " || text[j] === "\t")) j++;
    return j >= text.length || text[j] === "\n" || text[j] === "\r";
}

function lineLen(text, i) {
    const e = text.indexOf("\n", i);
    return (e < 0 ? text.length : e) - i;
}

function selftest() {
    const sample =
        'const char* u = "http://example/*not*/";\n' +
        "char s = '/';\n" +
        'const char* e = "\\"//still a string\\"";\n' +
        "int a; // planted line comment\n" +
        "/* planted\n   block */ int b;\n" +
        "int c = 1 / 2;\n";
    const got = commentLines(sample);
    if (!(got.length === 2 && got[0] === 4 && got[1] === 5)) return false;
    const hdr = "/* one-line doc */\nint f(void);\n/* two\n   lines */\nint g(void);\n/* three\n   long\n   lines */\nint h(void);\n" +
        "// line doc\nint i(void);\nint j; /* trailing */\n  /* indented */\nint k(void);\n/* floating */\n\nint l(void);\n";
    const hb = disallowed("src/core/ds/ds-x.h", hdr), cb = disallowed("src/core/ds/ds-x.c", hdr), ob = disallowed("src/vm/x.h", hdr), kb = disallowed("src/core/dyn-x.h", hdr), nb = disallowed("src/core/term/t-x.h", hdr);
    return hb.join() === "6,12" && kb.join() === hb.join() && nb.join() === hb.join() && cb.join() === "3,6,12" && ob.join() === cb.join();
}

export function disallowed(rel, text) {
    const docs = /^src\/core\/(?:[^/]+\/)*[^/]+\.h$/.test(rel.replace(/^\.\//, ""));
    return commentSpans(text).filter((s) => !((docs && s.block && s.col0 && s.own && s.lines <= 2) || (s.solo && s.lines === 1 && s.len <= 120))).map((s) => s.line);
}

function main() {
    const o = new Out();
    const root = scriptArgs.length > 1 ? scriptArgs[1] : ".";
    if (!selftest()) {
        o.print("FAIL: check-no-comments self-test: the lexer missed a planted comment or flagged a literal");
        o.flush();
        return 2;
    }
    const files = [];
    for (const [base, , names] of walk(join(root, "src")))
        for (const name of names) if (name.endsWith(".c") || name.endsWith(".h")) files.push(join(base, name));
    files.sort();
    const bad = [];
    for (const path of files)
        for (const ln of disallowed(relpath(path, root), readText(path, "latin1"))) bad.push(relpath(path, root) + ":" + ln);
    if (bad.length) {
        o.print(`FAIL: ${bad.length} comment(s) in engine sources (owner directive: one-line comments only):`);
        for (const b of bad.slice(0, 50)) o.print("  " + b);
        if (bad.length > 50) o.print(`  ... and ${bad.length - 50} more`);
        o.flush();
        return 1;
    }
    o.print(`no-comments: ${files.length} engine source files clean (one-line comments allowed; self-test planted 2, caught 2, ignored 3 literals)`);
    o.flush();
    return 0;
}

sys.exit(main());
