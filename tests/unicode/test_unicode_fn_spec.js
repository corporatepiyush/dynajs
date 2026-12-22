// covers: contract dyna:unicode.* -- function-level spec for width, graphemes, slice, truncate, pad, and wrap
import { describeModule, gen, verify } from "dyna:test";
import {
    unicodeVersion,
    width,
    charWidth,
    countGraphemes,
    graphemes,
    slice,
    truncate,
    pad,
    wrap,
} from "dyna:unicode";

const m = describeModule("dyna:unicode");

const richClusterGen = gen.map(
    gen.array(
        gen.oneOf([
            "a",
            "Z",
            " ",
            "\t",
            "\r\n",
            "\n",
            "\0",
            "é",
            "e\u0301",
            "日",
            "Ａ",
            "🚀",
            "👨‍👩‍👧‍👦",
            "🇺🇸",
            "👍🏽",
            "❤\uFE0F",
            "❤\uFE0E",
            "\u00AD",
            "\uFFFD",
            "±",
        ]),
        { min: 0, max: 16 }
    ),
    (xs) => xs.join("")
);

const normSampleGen = gen.map(
    gen.array(
        gen.oneOf([
            "a",
            "A",
            "é",
            "e\u0301",
            "\u212B",
            "\u00C5",
            "ﬁ",
            "²",
            "が",
            "か\u3099",
            "한",
            "\u1112\u1161\u11AB",
            "🚀",
        ]),
        { min: 0, max: 12 }
    ),
    (xs) => xs.join("")
);

m.fn("unicodeVersion", (t) => {
    t.it("reports Unicode 18.0.0", (a) => {
        a.expect(unicodeVersion).toBe("18.0.0");
    });

    t.it("verifies NFC, NFD, NFKC, and NFKD normalization idempotency with consistent grapheme counts", (a) => {
        for (const form of ["NFC", "NFD", "NFKC", "NFKD"]) {
            verify.idempotent(a, {
                fn: (s) => s.normalize(form),
                gen: normSampleGen,
                trials: 40,
                seed: 6000 + form.charCodeAt(form.length - 1),
            });
        }
        a.expect(width("é")).toBe(width("e\u0301"));
        a.expect(countGraphemes("é")).toBe(countGraphemes("e\u0301"));
        a.expect(width("한")).toBe(width("\u1112\u1161\u11AB"));
        a.expect(countGraphemes("한")).toBe(countGraphemes("\u1112\u1161\u11AB"));
    });
});

m.fn("width", (t) => {
    t.param("display width matrix across ASCII, CJK, combining marks, emoji, variation selectors, and controls", [
        { s: "", opts: undefined, want: 0 },
        { s: "hello", opts: undefined, want: 5 },
        { s: "日本語", opts: undefined, want: 6 },
        { s: "e\u0301", opts: undefined, want: 1 },
        { s: "\u0301", opts: undefined, want: 0 },
        { s: "\x00\x07\x1B", opts: undefined, want: 0 },
        { s: "\u00AD", opts: undefined, want: 1 },
        { s: "🚀", opts: undefined, want: 2 },
        { s: "👨‍👩‍👧‍👦", opts: undefined, want: 2 },
        { s: "🇺🇸", opts: undefined, want: 2 },
        { s: "👍🏽", opts: undefined, want: 2 },
        { s: "❤\uFE0F", opts: undefined, want: 2 },
        { s: "❤\uFE0E", opts: undefined, want: 1 },
        { s: "±", opts: { ambiguous: 1 }, want: 1 },
        { s: "±", opts: { ambiguous: 2 }, want: 2 },
        { s: "\uFFFD", opts: { ambiguous: 1 }, want: 1 },
        { s: "\uFFFD", opts: { ambiguous: 2 }, want: 2 },
        { s: "a\tb", opts: { tabSize: 8 }, want: 9 },
        { s: "a\tb", opts: { tabSize: 4 }, want: 5 },
        { s: "a\tb", opts: { tabSize: 0 }, want: 2 },
        { s: "ab\ncdef\ng", opts: { multiline: false }, want: 7 },
        { s: "ab\ncdef\ng", opts: { multiline: true }, want: 4 },
    ], (a, row) => {
        a.expect(width(row.s, row.opts)).toBe(row.want);
    });

    t.it("accepts Uint8Array, ArrayBuffer, SharedArrayBuffer, invalid UTF-8, and lone surrogates", (a) => {
        const bytes = new TextEncoder().encode("hi日本");
        a.expect(width(bytes)).toBe(6);
        a.expect(width(bytes.buffer)).toBe(6);

        const sab = new SharedArrayBuffer(bytes.byteLength);
        new Uint8Array(sab).set(bytes);
        a.expect(width(sab)).toBe(6);

        const badUtf8 = new Uint8Array([0xFF, 0xFE]);
        a.expect(width(badUtf8, { ambiguous: 1 })).toBe(2);
        a.expect(width(badUtf8, { ambiguous: 2 })).toBe(4);

        const lone = "\uD800";
        a.expect(width(lone, { ambiguous: 1 })).toBe(1);
        a.expect(width(lone, { ambiguous: 2 })).toBe(2);
    });

    t.it("rejects invalid options and hostile arguments", (a) => {
        verify.rejectsAll(a, (opts) => width("abc", opts), [
            { unknown: 1 },
            { ambiguous: 3 },
            { tabSize: -1 },
            { tabSize: 257 },
            "bad",
        ]);
        verify.hostileArgs(a, (x) => width(x));
        verify.prototypeIntegrity(a, () => {
            width("hello 日本 🚀", { multiline: true, tabSize: 4 });
        });
    });
});

m.fn("charWidth", (t) => {
    t.param("single code point width matrix", [
        { cp: 0x00, opts: undefined, want: 0 },
        { cp: 0x41, opts: undefined, want: 1 },
        { cp: 0x00AD, opts: undefined, want: 1 },
        { cp: 0x0301, opts: undefined, want: 0 },
        { cp: 0x4E2D, opts: undefined, want: 2 },
        { cp: 0x1F680, opts: undefined, want: 2 },
        { cp: 0xD800, opts: { ambiguous: 1 }, want: 1 },
        { cp: 0xD800, opts: { ambiguous: 2 }, want: 2 },
        { cp: 0x00B1, opts: { ambiguous: 1 }, want: 1 },
        { cp: 0x00B1, opts: { ambiguous: 2 }, want: 2 },
        { cp: 0x10FFFF, opts: undefined, want: 1 },
    ], (a, row) => {
        a.expect(charWidth(row.cp, row.opts)).toBe(row.want);
    });

    t.it("rejects out-of-range code points, unsupported options, and hostile arguments", (a) => {
        verify.rejectsAll(a, (cp) => charWidth(cp), [-1, 0x110000, NaN, Infinity, 1.5], RangeError);
        verify.rejectsAll(a, (opts) => charWidth(0x41, opts), [
            { tabSize: 8 },
            { unknown: 1 },
            { ambiguous: 0 },
        ]);
        verify.hostileArgs(a, (x) => charWidth(x));
        verify.prototypeIntegrity(a, () => {
            charWidth(0x1F680);
        });
    });
});

m.fn("countGraphemes", (t) => {
    t.it("matches graphemes(s).length differentially across complex Unicode clusters", (a) => {
        verify.differential(a, {
            impl: (s) => countGraphemes(s),
            oracle: (s) => graphemes(s).length,
            gen: richClusterGen,
            trials: 80,
            seed: 6101,
        });
    });

    t.it("handles CRLF, flags, ZWJ, ByteView, SharedArrayBuffer, invalid UTF-8, and NUL", (a) => {
        a.expect(countGraphemes("")).toBe(0);
        a.expect(countGraphemes("\r\n")).toBe(1);
        a.expect(countGraphemes("👨‍👩‍👧‍👦")).toBe(1);
        a.expect(countGraphemes("🇺🇸")).toBe(1);
        a.expect(countGraphemes("🇺🇸🇺")).toBe(2);
        a.expect(countGraphemes("a\0b")).toBe(3);

        const bytes = new TextEncoder().encode("a\r\n👨‍👩‍👧‍👦");
        a.expect(countGraphemes(bytes)).toBe(3);
        a.expect(countGraphemes(bytes.buffer)).toBe(3);
        const sab = new SharedArrayBuffer(bytes.byteLength);
        new Uint8Array(sab).set(bytes);
        a.expect(countGraphemes(sab)).toBe(3);

        a.expect(countGraphemes(new Uint8Array([0xFF, 0x80]))).toBe(2);
        verify.hostileArgs(a, (x) => countGraphemes(x));
        verify.prototypeIntegrity(a, () => {
            countGraphemes("e\u0301🚀");
        });
    });
});

m.fn("graphemes", (t) => {
    t.it("roundtrips exact string concatenation and splits UAX #29 clusters", (a) => {
        verify.roundtrip(a, {
            encode: (s) => graphemes(s),
            decode: (arr) => arr.join(""),
            gen: richClusterGen,
            trials: 80,
            seed: 6201,
        });
        a.expect(graphemes("a\r\ne\u0301👨‍👩‍👧‍👦🇺🇸")).toEqual(["a", "\r\n", "e\u0301", "👨‍👩‍👧‍👦", "🇺🇸"]);
        a.expect(graphemes("")).toEqual([]);
    });

    t.it("rejects non-strings and preserves prototype integrity", (a) => {
        verify.rejectsAll(a, (x) => graphemes(x), [null, undefined, 42, new Uint8Array([65])], TypeError);
        verify.hostileArgs(a, (x) => graphemes(x));
        verify.prototypeIntegrity(a, () => {
            graphemes("hello 🌍");
        });
    });
});

m.fn("slice", (t) => {
    t.it("slices by display column bounds, drops crossing wide clusters, and handles zero-width marks", (a) => {
        a.expect(slice("abcdef", 1, 4)).toBe("bcd");
        a.expect(slice("abcdef", 2)).toBe("cdef");
        a.expect(slice("abcdef")).toBe("abcdef");
        a.expect(slice("abcdef", 4, 2)).toBe("");

        a.expect(slice("a日b", 0, 2)).toBe("a");
        a.expect(slice("a日b", 1, 3)).toBe("日");
        a.expect(slice("a日b", 2, 4)).toBe("b");
        a.expect(slice("\u0301a\u0301", 0, 1)).toBe("\u0301a\u0301");
        a.expect(slice("±a", 0, 2, { ambiguous: 2 })).toBe("±");
        a.expect(slice("a\tb", 0, 5, { tabSize: 4 })).toBe("a\tb");
    });

    t.property("sliced output without tabs never exceeds requested column span",
        { seed: 6301, trials: 60 },
        [richClusterGen, gen.int(0, 8), gen.int(0, 12)],
        (a, text, lo, delta) => {
            const hi = lo + delta;
            const out = slice(text, lo, hi, { tabSize: 0 });
            a.ok(width(out, { tabSize: 0 }) <= delta);
        }
    );

    t.it("rejects invalid bounds, unknown options, and hostile arguments", (a) => {
        verify.rejectsAll(a, (b) => slice("abc", b, 3), [-1, NaN, 1.5], RangeError);
        verify.rejectsAll(a, (b) => slice("abc", 0, b), [-1, NaN, 1.5], RangeError);
        verify.rejectsAll(a, (opts) => slice("abc", 0, 2, opts), [
            { unknown: true },
            { ambiguous: 3 },
            { tabSize: -1 },
        ]);
        verify.hostileArgs(a, (x) => slice(x, 0, 2));
        verify.prototypeIntegrity(a, () => {
            slice("a日b", 1, 3);
        });
    });
});

m.fn("truncate", (t) => {
    t.it("truncates at end, start, and middle with custom ellipsis and never exceeds columns", (a) => {
        a.expect(truncate("hello", 10)).toBe("hello");
        a.expect(truncate("hello world", 6)).toBe("hello…");
        a.expect(truncate("hello world", 6, { position: "start" })).toBe("…world");
        a.expect(truncate("hello world", 7, { position: "middle" })).toBe("hel…rld");
        a.expect(truncate("hello world", 8, { ellipsis: "..." })).toBe("hello...");
        a.expect(truncate("hello", 2, { ellipsis: "..." })).toBe("..");
        a.expect(truncate("hello", 0)).toBe("");
        a.expect(truncate("日本語テスト", 5)).toBe("日本…");
        a.expect(width(truncate("日本語テスト", 5))).toBeLessThanOrEqual(5);
    });

    t.it("is idempotent across positions and options", (a) => {
        for (const position of ["end", "start", "middle"]) {
            verify.idempotent(a, {
                fn: (s) => truncate(s, 6, { position, tabSize: 4 }),
                gen: richClusterGen,
                trials: 40,
                seed: 6400 + position.length,
            });
        }
    });

    t.it("rejects invalid columns, bad options, and hostile arguments", (a) => {
        verify.rejectsAll(a, (cols) => truncate("abc", cols), [-1, 16777217, NaN, 1.5], RangeError);
        verify.rejectsAll(a, (opts) => truncate("abc", 2, opts), [
            { position: "left" },
            { unknown: 1 },
            { ellipsis: 123 },
            { ambiguous: 5 },
        ]);
        verify.hostileArgs(a, (x) => truncate(x, 4));
        verify.prototypeIntegrity(a, () => {
            truncate("hello world", 5, { position: "middle" });
        });
    });
});

m.fn("pad", (t) => {
    t.it("pads left, right, and center with custom fill and preserves wider strings", (a) => {
        a.expect(pad("ab", 5)).toBe("ab   ");
        a.expect(pad("ab", 5, { align: "right" })).toBe("   ab");
        a.expect(pad("ab", 5, { align: "center" })).toBe(" ab  ");
        a.expect(pad("ab", 5, { align: "center", fill: "." })).toBe(".ab..");
        a.expect(pad("abcdef", 4)).toBe("abcdef");
        a.expect(pad("日", 4)).toBe("日  ");
        a.expect(width(pad("日", 4))).toBe(4);
        a.expect(width(pad("\u0301", 3, { align: "right", fill: "-" }))).toBe(3);
    });

    t.it("is idempotent across alignments", (a) => {
        const plainGen = gen.map(
            gen.array(gen.oneOf(["a", "日", "🚀", "e\u0301"]), { min: 0, max: 6 }),
            (xs) => xs.join("")
        );
        for (const align of ["left", "right", "center"]) {
            verify.idempotent(a, {
                fn: (s) => pad(s, 8, { align, fill: "." }),
                gen: plainGen,
                trials: 40,
                seed: 6500 + align.length,
            });
        }
    });

    t.it("rejects invalid fill, columns, options, and hostile arguments", (a) => {
        verify.rejectsAll(a, (fill) => pad("a", 4, { fill }), ["", "ab", "日", "\u0301", "🇺🇸"], RangeError);
        verify.rejectsAll(a, (cols) => pad("a", cols), [-1, 16777217, NaN, 1.5], RangeError);
        verify.rejectsAll(a, (opts) => pad("a", 4, opts), [
            { align: "justify" },
            { unknown: 1 },
            { ambiguous: 4 },
        ]);
        verify.hostileArgs(a, (x) => pad(x, 4));
        verify.prototypeIntegrity(a, () => {
            pad("hi", 6, { align: "center", fill: "_" });
        });
    });
});

m.fn("wrap", (t) => {
    t.it("wraps greedily at blanks and newlines with hard and trim options", (a) => {
        a.expect(wrap("hello world foo", 11)).toEqual(["hello world", "foo"]);
        a.expect(wrap("a\nb\nc", 10)).toEqual(["a", "b", "c"]);
        a.expect(wrap("superlongword", 5)).toEqual(["superlongword"]);
        a.expect(wrap("superlongword", 5, { hard: true })).toEqual(["super", "longw", "ord"]);
        a.expect(wrap("  hello   world  ", 6, { trim: true })).toEqual(["hello", "world"]);
        a.expect(wrap("a\u00A0b c", 3)).toEqual(["a\u00A0b", "c"]);
        a.expect(wrap("日", 1, { hard: true })).toEqual(["日"]);
        a.expect(wrap("日本語", 4, { hard: true })).toEqual(["日本", "語"]);
        a.expect(wrap("±±", 2, { hard: true, ambiguous: 2 })).toEqual(["±", "±"]);
    });

    t.it("rejects invalid columns, unknown options, and hostile arguments", (a) => {
        verify.rejectsAll(a, (cols) => wrap("a b", cols), [0, -1, 16777217, NaN, 1.5], RangeError);
        verify.rejectsAll(a, (opts) => wrap("a b", 5, opts), [
            { unknown: 1 },
            { ambiguous: 3 },
            { tabSize: 300 },
            "bad",
        ]);
        verify.hostileArgs(a, (x) => wrap(x, 10));
        verify.prototypeIntegrity(a, () => {
            wrap("hello world", 5, { hard: true, trim: true });
        });
    });
});

m.run();
