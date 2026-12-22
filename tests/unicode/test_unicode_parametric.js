// covers: contract dyna:unicode.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as U from "dyna:unicode";

const t = suite("unicode-parametric");
const tr = createTracker("unicode");

t.test("unicodeVersion, charWidth, width, countGraphemes, graphemes, slice, truncate, pad, wrap", (a) => {
    a.eq(U.unicodeVersion, "18.0.0");

    a.eq(U.charWidth(0x41), 1);
    a.eq(U.charWidth(0x0301), 0);
    a.eq(U.charWidth(0x4e2d), 2);
    a.eq(U.charWidth(0x1f600), 2);
    a.eq(U.charWidth(0xfffd, { ambiguous: 1 }), 1);
    a.eq(U.charWidth(0xfffd, { ambiguous: 2 }), 2);
    a.throws(() => U.charWidth(-1), RangeError);
    a.throws(() => U.charWidth(0x110000), RangeError);

    a.eq(U.width("hello"), 5);
    a.eq(U.width("中日本"), 6);
    a.eq(U.width("e\u0301"), 1);
    a.eq(U.width("👨‍👩‍👧‍👦"), 2);
    a.eq(U.width("a\tb", { tabSize: 8 }), 9);
    a.eq(U.width("a\tb", { tabSize: 0 }), 2);
    a.eq(U.width("ab\ncdef", { multiline: false }), 6);
    a.eq(U.width("ab\ncdef", { multiline: true }), 4);

    const bytes = new TextEncoder().encode("café日本");
    a.eq(U.width(bytes), 8);
    a.eq(U.countGraphemes(bytes), 6);
    const sab = new SharedArrayBuffer(bytes.length);
    new Uint8Array(sab).set(bytes);
    a.eq(U.width(sab), 8);
    a.eq(U.countGraphemes(sab), 6);

    a.eq(U.countGraphemes("a\r\nb"), 3);
    a.deep(U.graphemes("a\r\ne\u0301🚀"), ["a", "\r\n", "e\u0301", "🚀"]);

    a.eq(U.slice("a中b日c", 1, 5), "中b");
    a.eq(U.slice("a中b日c", 2, 5), "b");

    a.eq(U.truncate("hello world", 5), "hell…");
    a.eq(U.truncate("hello world", 5, { position: "start" }), "…orld");
    a.eq(U.truncate("hello world", 5, { position: "middle" }), "he…ld");
    a.eq(U.truncate("hi", 10), "hi");

    a.eq(U.pad("hi", 5, { align: "left" }), "hi   ");
    a.eq(U.pad("hi", 5, { align: "right" }), "   hi");
    a.eq(U.pad("hi", 5, { align: "center" }), " hi  ");
    a.eq(U.pad("hi", 5, { fill: "." }), "hi...");
    a.throws(() => U.pad("hi", 5, { fill: "中" }), RangeError);
    a.throws(() => U.pad("hi", 5, { fill: "ab" }), RangeError);

    a.deep(U.wrap("one two three four", 7), ["one two", "three", "four"]);
    a.deep(U.wrap("abcdefghij", 4, { hard: true }), ["abcd", "efgh", "ij"]);
    a.deep(U.wrap("  hi  \n  there  ", 10, { trim: true }), ["hi", "there"]);
    a.throws(() => U.wrap("hi", 0), RangeError);
    a.throws(() => U.width("hi", { bogus: 1 }), TypeError);
    a.throws(() => U.width(123), TypeError);
    tr.hitN("edge", 32, "unicode.core");
});

t.test("randomized parametric invariants across graphemes, width, slice, truncate, pad, wrap", (a) => {
    const rng = makeRng(2901);
    const pool = ["a", "Z", " ", "e\u0301", "中", "日", "🚀", "👨‍👩‍👧‍👦", "🇺🇸", "\t", "1"];
    const iters = sanScale(120, 45);

    for (let i = 0; i < iters; i++) {
        const s = Array.from({ length: rng.range(0, 20) }, () => rng.pick(pool)).join("");
        const gs = U.graphemes(s);
        a.eq(gs.join(""), s, "graphemes roundtrip");
        a.eq(gs.length, U.countGraphemes(s), "countGraphemes === graphemes.length");

        const w = U.width(s);
        a.ok(Number.isInteger(w) && w >= 0);

        const cap = rng.range(0, 12);
        for (const position of ["end", "start", "middle"]) {
            const trc = U.truncate(s, cap, { position });
            a.ok(U.width(trc) <= cap, `truncate(${position}, ${cap}) width <= cap`);
            tr.hit("invariant", "truncate");
        }

        const padW = rng.range(0, 16);
        const align = rng.pick(["left", "right", "center"]);
        const padded = U.pad(s.replace(/\t/g, " "), padW, { align });
        const cleanW = U.width(s.replace(/\t/g, " "));
        a.eq(U.width(padded), Math.max(cleanW, padW), "pad exact width");

        const sStart = rng.range(0, 10);
        const sEnd = sStart + rng.range(0, 10);
        const sl = U.slice(s.replace(/\t/g, " "), sStart, sEnd);
        a.ok(U.width(sl) <= sEnd - sStart, "slice width <= end - start");

        const wrapCol = rng.range(2, 10);
        const lines = U.wrap(s.replace(/\t/g, " "), wrapCol, { hard: true, trim: true });
        a.ok(Array.isArray(lines) && lines.length >= 1);
        for (const ln of lines) {
            if (U.countGraphemes(ln) > 1) a.ok(U.width(ln) <= wrapCol);
        }
        tr.hitN("random", 3, "unicode.invariants");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
