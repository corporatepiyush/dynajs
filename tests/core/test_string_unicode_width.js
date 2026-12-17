// covers: c:src/builtins/builtin-string-width.c c:src/core/unicode-width/uw-seg.c c:src/core/unicode-width/uw-text.c
// String#graphemes/displayWidth/wrapAnsi share one UAX #29 + UAX #11 core with dyna:unicode: conformance (GraphemeBreakTest.txt) and
// a differential over every code point, random strings (8-bit and 16-bit, lone surrogates, CR LF, tabs) and ANSI-escaped text.
import * as U from "dyna:unicode";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const t = suite("test_string_unicode_width");
const DIR = sys.getEnv("UCD_DIR") || "tests/corpus/ucd/18.0.0";
const ESC = "\u001b";

let seed = 0x1d872b41 >>> 0;
const rnd = (n) => { seed ^= seed << 13; seed >>>= 0; seed ^= seed >>> 17; seed ^= seed << 5; seed >>>= 0; return seed % n; };

const WIDE = ["a", "b", " ", "\t", "\n", "\r", "\r\n", "\u0000", "\u007f", "\u0085", "\u00a9", "\u00ad", "\u00e9", "\u0301", "\u0903", "\u302e",
    "\u0915", "\u094d", "\u0937", "\u093c", "\u0600", "\u0d4e", "\u1100", "\u1160", "\u11a8", "\uac00", "\uac01", "\u200d", "\u200b", "\ufe0f", "\ufe0e",
    "\u2764", "\u261d", "\u4e2d", "\uff21", "\ufffd", "\u{1f1e6}", "\u{1f1e7}", "\u{1f600}", "\u{1f468}", "\u{1f3fb}", "\u{e0067}", "\ud800", "\udc00", "\udbff"];
const NARROW = ["a", "b", " ", "\t", "\n", "\r", "\r\n", "\u0000", "\u001f", "\u007f", "\u0080", "\u0085", "\u009f", "\u00a0", "\u00a9", "\u00ad", "\u00ae", "\u00e9", "\u00ff", "x".repeat(70)];
const gen = (pool, n) => { let s = ""; for (let i = 0; i < n; i++) s += pool[rnd(pool.length)]; return s; };
const scrub = (s) => s.toWellFormed();
const uw = (s, amb) => U.width(s, { tabSize: 0, ambiguous: amb || 1 });

function same(s, what) {
    const g = s.graphemes();
    if (g.join("") !== s) return what + ": graphemes do not rejoin";
    const want = U.graphemes(scrub(s));
    if (g.length !== want.length) return what + ": " + g.length + " clusters, dyna:unicode " + want.length;
    for (let i = 0; i < g.length; i++)
        if (scrub(g[i]) !== want[i]) return what + ": cluster " + i;
    if (s.displayWidth() !== uw(s)) return what + ": width " + s.displayWidth() + " vs " + uw(s);
    if (s.displayWidth({ ambiguousAsWide: true }) !== uw(s, 2)) return what + ": ambiguous width";
    return null;
}

t.test("GraphemeBreakTest.txt through String#graphemes", (a) => {
    let lines = 0, bad = "";
    for (const line of file.readFile(DIR + "/GraphemeBreakTest.txt").split("\n")) {
        const body = line.split("#")[0].trim();
        if (!body) continue;
        const want = body.split("\u00f7").map((x) => x.trim()).filter((x) => x)
            .map((x) => String.fromCodePoint(...x.split("\u00d7").map((h) => parseInt(h.trim(), 16))));
        const got = want.join("").graphemes();
        lines++;
        if (!bad && JSON.stringify(got) !== JSON.stringify(want)) bad = line;
    }
    a.eq(bad, "");
    a.ok(lines >= 800, "parsed " + lines);
});

t.test("every code point, alone and joined, matches dyna:unicode", (a) => {
    let bad = null, n = 0;
    for (let c = 0; c < 0x110000 && !bad; c++) {
        if (c === 0x1b || c === 0x9b) continue;
        const s = String.fromCodePoint(c), hex = "U+" + c.toString(16);
        bad = same(s, hex) || same("a" + s, "a " + hex);
        if (!bad && (c < 0x3000 || c % 7 === 0)) bad = same("\u0915\u094d" + s + s + "\u200d" + s, "ctx " + hex);
        n++;
    }
    a.eq(bad, null);
    a.eq(n, 0x110000 - 2);
});

t.test("random 8-bit and 16-bit strings match dyna:unicode", (a) => {
    let bad = null;
    for (let i = 0; i < 6000 && !bad; i++) {
        const s = gen(i % 3 === 0 ? NARROW : WIDE, i % 50 === 0 ? 200 + rnd(100) : rnd(12));
        bad = same(s, JSON.stringify(s));
    }
    a.eq(bad, null);
});

t.test("ANSI escapes: width equals the width of the stripped text", (a) => {
    const SEQ = [ESC + "[31m", ESC + "[0m", ESC + "[38;5;196m", "\u009b1m", ESC + "]8;;u\u0007", ESC + "]0;t" + ESC + "\\", ESC + "M"];
    let bad = null;
    for (let i = 0; i < 6000 && !bad; i++) {
        let s = "";
        const pool = i % 2 ? NARROW : WIDE;
        for (let k = rnd(8); k > 0; k--) s += rnd(3) ? pool[rnd(pool.length)] : SEQ[rnd(SEQ.length)];
        const plain = s.stripAnsi();
        if (s.displayWidth() !== uw(plain) || s.displayWidth({ ambiguousAsWide: true }) !== uw(plain, 2))
            bad = JSON.stringify(s) + " " + s.displayWidth() + " vs " + uw(plain);
    }
    a.eq(bad, null);
    a.eq(("\u0600" + ESC + "[0ma").displayWidth(), "\u0600a".displayWidth());
    a.eq(("\u{1f1e6}" + ESC + "[0m\u{1f1e7}").displayWidth(), 2);
    a.eq(("e" + ESC + "[0m\u0301x").displayWidth(), 2);
    a.eq(("a\r" + ESC + "[0m\nb").displayWidth(), 2);
    a.eq((ESC + "[1m\u4e2d" + ESC + "[0m").displayWidth(), 4 - 2);
});

t.test("old own-table divergences", (a) => {
    a.eq("\u0915\u094d\u0937".graphemes().length, 1);
    a.eq("\u0915\u094d\u0937\u093f".displayWidth(), 1);
    a.eq("a\u0903".graphemes().length, 1);
    a.eq("\u1100\u1161\u11a8".graphemes().length, 1);
    a.eq("\u0600a".graphemes().length, 1);
    a.deep("a\r\nb".graphemes(), ["a", "\r\n", "b"]);
    a.eq("\u00ad".displayWidth(), 1);
    a.eq("\ud800".displayWidth({ ambiguousAsWide: true }), 2);
});

t.test("wrapAnsi never splits a cluster and keeps line feeds", (a) => {
    a.eq("ab\r\ncd".wrapAnsi(10), "ab\r\ncd");
    a.eq("ab\r\ncd ef".wrapAnsi(2), "ab\r\ncd\nef");
    a.eq("\u0915\u094d\u0937".repeat(3).wrapAnsi(1, { hard: true }), "\u0915\u094d\u0937\n\u0915\u094d\u0937\n\u0915\u094d\u0937");
    a.eq("a\u0600 b".wrapAnsi(10), "a\u0600 b");
    a.eq("ab  \u0301cd".wrapAnsi(2).includes(" \u0301"), true);
    a.eq("ab \u0301cd".wrapAnsi(2, { hard: true }).includes(" \u0301"), true);
    a.eq((ESC + "[31m\u{1f600}\u{1f600}").wrapAnsi(2, { hard: true }).stripAnsi(), "\u{1f600}\n\u{1f600}");
    a.eq("abc\td".wrapAnsi(3, { hard: true }), "abc\nd");
    a.eq("ab\r\ncd e".wrapAnsi(4), "ab\r\ncd e");
    const sentinel = new URIError("cols");
    a.throws(() => "a".wrapAnsi({ valueOf() { throw sentinel; } }), URIError);
    let bad = null;
    for (let i = 0; i < 4000 && !bad; i++) {
        const pool = i % 3 === 0 ? NARROW : WIDE, cols = 1 + rnd(6);
        const s = gen(pool, rnd(14)).replaceAll("\r", "");
        const out = s.wrapAnsi(cols, { hard: true });
        if (out.replace(/[ \t\n]/g, "") !== s.replace(/[ \t\n]/g, "")) bad = "text lost " + JSON.stringify([s, cols, out]);
        const clusters = s.graphemes();
        for (const line of out.split("\n")) {
            const g = line.graphemes();
            if (line.displayWidth() > cols && g.filter((x) => x.displayWidth()).length > 1) bad = "wide line " + JSON.stringify([s, cols, line]);
            if (g.some((x) => !clusters.includes(x) && x !== " ")) bad = "split cluster " + JSON.stringify([s, cols, x, out]);
        }
    }
    a.eq(bad, null);
});

await t.run();
