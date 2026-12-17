// covers: contract dyna:yaml.* -- function-level spec for YAML Parse, ParseAll, ParseStream, and Stringify
import { describeModule, gen, verify } from "dyna:test";
import { Parse, ParseAll, Stringify, ParseStream } from "dyna:yaml";

const m = describeModule("dyna:yaml");

function normalizeNegZero(v) {
    if (typeof v === "number" && Object.is(v, -0)) return 0;
    if (Array.isArray(v)) return v.map(normalizeNegZero);
    if (v && typeof v === "object") {
        const out = {};
        for (const k of Object.keys(v)) out[k] = normalizeNegZero(v[k]);
        return out;
    }
    return v;
}

const yamlSpecialStringGen = {
    generate(rng) {
        const pool = [
            "",
            "true",
            "false",
            "null",
            "~",
            "0",
            "123",
            "-42",
            "0x10",
            "0o77",
            ".inf",
            "-.inf",
            ".nan",
            "yes",
            "no",
            "a: b",
            "line1\nline2\n",
            "  padded  ",
            "# not a comment",
            "quote\"and'single",
            "nul\0inside",
            "café 日本語 🚀",
            "long ".repeat(25).trim(),
        ];
        return rng.pick(pool);
    },
    shrink() {
        return [];
    },
};

const yamlDocListGen = {
    generate(rng) {
        const count = rng.int(1, 5);
        const docs = [];
        for (let i = 0; i < count; i++) {
            const pick = rng.int(0, 3);
            if (pick === 0) docs.push({ k: yamlSpecialStringGen.generate(rng), n: rng.int(-100, 100) });
            else if (pick === 1) docs.push([rng.int(0, 50), rng.bool(0.5), null]);
            else if (pick === 2) docs.push(yamlSpecialStringGen.generate(rng));
            else docs.push(rng.int(-1000, 1000));
        }
        return docs;
    },
    shrink() {
        return [];
    },
};

m.fn("Parse", (t) => {
    t.param("YAML 1.2 core schema scalars", [
        { yaml: "k: null\n", want: null },
        { yaml: "k: Null\n", want: null },
        { yaml: "k: NULL\n", want: null },
        { yaml: "k: ~\n", want: null },
        { yaml: "k:\n", want: null },
        { yaml: "k: true\n", want: true },
        { yaml: "k: True\n", want: true },
        { yaml: "k: TRUE\n", want: true },
        { yaml: "k: false\n", want: false },
        { yaml: "k: False\n", want: false },
        { yaml: "k: FALSE\n", want: false },
        { yaml: "k: yes\n", want: "yes" },
        { yaml: "k: no\n", want: "no" },
        { yaml: "k: 0\n", want: 0 },
        { yaml: "k: -42\n", want: -42 },
        { yaml: "k: +42\n", want: 42 },
        { yaml: "k: 0x1F\n", want: 31 },
        { yaml: "k: 0o755\n", want: 493 },
        { yaml: "k: 3.14\n", want: 3.14 },
        { yaml: "k: 1.5e2\n", want: 150 },
        { yaml: "k: .inf\n", want: Infinity },
        { yaml: "k: -.inf\n", want: -Infinity },
        { yaml: "k: +.Inf\n", want: Infinity },
        { yaml: "k: 0b101\n", want: "0b101" },
    ], (a, row) => {
        const got = Parse(row.yaml).k;
        a.expect(got).toBe(row.want);
    });

    t.it("parses .nan, -0.0, BOM, NUL in double-quoted strings, and escapes", (a) => {
        const doc = "\uFEFFnan_v: .nan\nneg_zero: -0.0\nesc: \"a\\nb\\tc\\0d\\\"e\\\\f\\u0041\"\nsingle: 'it''s raw'\n";
        const got = Parse(doc);
        a.expect(got.nan_v).toBeNaN();
        a.expect(Object.is(got.neg_zero, -0)).toBe(true);
        a.expect(got.esc).toBe("a\nb\tc\0d\"e\\fA");
        a.expect(got.single).toBe("it's raw");
    });

    t.it("parses multiline block scalars (| and > with chomping) and flow collections", (a) => {
        const doc = [
            "lit: |",
            "  line1",
            "  line2",
            "lit_strip: |-",
            "  no-trailing",
            "lit_keep: |+",
            "  keep-nl",
            "",
            "folded: >",
            "  hello",
            "  world",
            "folded_strip: >-",
            "  one",
            "  two",
            "flow_seq: [1, \"two\", true, null, [3, 4]]",
            "flow_map: {a: 1, b: [true, false], c: {d: \"ok\"}}",
        ].join("\n") + "\n";
        const got = Parse(doc);
        a.expect(got.lit).toBe("line1\nline2\n");
        a.expect(got.lit_strip).toBe("no-trailing");
        a.expect(got.lit_keep).toBe("keep-nl\n\n");
        a.expect(got.folded).toBe("hello world\n");
        a.expect(got.folded_strip).toBe("one two");
        a.expect(got.flow_seq).toEqual([1, "two", true, null, [3, 4]]);
        a.expect(got.flow_map).toEqual({ a: 1, b: [true, false], c: { d: "ok" } });
    });

    t.it("refuses YAML tags because only the core schema is resolved", (a) => {
        verify.rejectsAll(a, (src) => Parse(src), [
            "s: !!str 123\n",
            "i: !!int \"42\"\n",
            "c: !custom value\n",
        ], SyntaxError);
    });

    t.it("handles bigint option, D8 rounding, and 4096-digit string fallback", (a) => {
        const bigStr = "9007199254740993";
        const hugeStr = "9223372036854775808";
        const over4096 = "9".repeat(4097);
        const doc = "big: " + bigStr + "\nhuge: " + hugeStr + "\nover: " + over4096 + "\n";

        const lossy = Parse(doc);
        a.expect(typeof lossy.big).toBe("number");
        a.expect(lossy.big).toBe(Number(bigStr));
        a.expect(typeof lossy.huge).toBe("number");
        a.expect(typeof lossy.over).toBe("string");
        a.expect(lossy.over).toBe(over4096);

        const exact = Parse(doc, { bigint: true });
        a.expect(exact.big).toBe(9007199254740993n);
        a.expect(exact.huge).toBe(9223372036854775808n);
        a.expect(typeof exact.over).toBe("string");
        a.expect(exact.over).toBe(over4096);
    });

    t.it("enforces maxDepth, schema, and strict option bag validation", (a) => {
        a.expect(Parse("[1]", { maxDepth: 2 })).toEqual([1]);
        a.expect(() => Parse("[[1]]", { maxDepth: 2 })).toThrow(SyntaxError);
        a.expect(Parse("a: 1\n", { schema: "core" })).toEqual({ a: 1 });
        a.expect(() => Parse("a: 1\n", { schema: "full" })).toThrow(RangeError);

        verify.rejectsAll(a, (opts) => Parse("a: 1\n", opts), [
            123,
            "core",
            { unknown: true },
            { bigint: 1 },
            { bigint: "true" },
            { maxDepth: 0 },
            { maxDepth: 129 },
            { maxDepth: -1 },
            { maxDepth: "2" },
            { schema: "yaml11" },
        ]);
    });

    t.it("refuses anchors, aliases, billion-laughs, depth bombs, and malformed YAML", (a) => {
        const billionLaughs = [
            "a: &a [\"lol\", \"lol\", \"lol\"]",
            "b: &b [*a, *a, *a]",
            "c: &c [*b, *b, *b]",
        ].join("\n") + "\n";
        const deepFlow = "[".repeat(130) + "1" + "]".repeat(130);

        verify.rejectsAll(a, (src) => Parse(src), [
            "a: &anchor 1\nb: *anchor\n",
            "x: *alias\n",
            billionLaughs,
            deepFlow,
            "a: [1, 2\n",
            "a: {b: 1\n",
            "a: \"unterminated\n",
            "a: 'unterminated\n",
            "a: 1\n---\nb: 2\n",
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => Parse(x));
        verify.hostileArgs(a, (x) => Parse("a: 1\n", x));
        verify.prototypeIntegrity(a, () => {
            const o = Parse("__proto__: safe\nconstructor: 1\n");
            a.expect(Object.prototype.hasOwnProperty.call(o, "__proto__")).toBe(true);
        });
    });
});

m.fn("ParseAll", (t) => {
    t.it("parses multiple --- and ... delimited documents and empty inputs", (a) => {
        const text = [
            "---",
            "a: 1",
            "...",
            "---",
            "- x",
            "- y",
            "---",
            "\"hello\"",
            "...",
        ].join("\n") + "\n";
        const docs = ParseAll(text);
        a.expect(docs).toEqual([{ a: 1 }, ["x", "y"], "hello"]);
        a.expect(ParseAll("")).toEqual([]);
    });

    t.it("respects maxDepth, schema, and bigint options and rejects invalid inputs", (a) => {
        const docs = ParseAll("---\n9007199254740993\n---\n-9223372036854775808\n", { bigint: true });
        a.expect(docs).toEqual([9007199254740993n, -9223372036854775808n]);

        verify.rejectsAll(a, (src) => ParseAll(src), [
            "---\na: &a 1\nb: *a\n",
            "---\n" + "[".repeat(130) + "]" .repeat(130),
            "---\na: \"unclosed\n",
        ]);

        verify.rejectsAll(a, (opts) => ParseAll("---\na: 1\n", opts), [
            123,
            { unknown: 1 },
            { schema: "full" },
            { maxDepth: 0 },
            { bigint: "yes" },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => ParseAll(x));
        verify.hostileArgs(a, (x) => ParseAll("a: 1\n", x));
        verify.prototypeIntegrity(a, () => {
            ParseAll("---\na: 1\n---\nb: 2\n");
        });
    });
});

m.fn("ParseStream", (t) => {
    t.it("lazily yields documents matching ParseAll differentially", (a) => {
        verify.differential(a, {
            impl: (docs) => {
                const streamText = docs.map((d) => "---\n" + Stringify(d)).join("");
                const it = ParseStream(streamText);
                const out = [];
                while (true) {
                    const step = it.next();
                    if (step.done) break;
                    out.push(step.value);
                }
                return out;
            },
            oracle: (docs) => {
                const streamText = docs.map((d) => "---\n" + Stringify(d)).join("");
                return ParseAll(streamText);
            },
            gen: yamlDocListGen,
            trials: 40,
            seed: 20260601,
        });
    });

    t.it("yields valid prefix documents, reports document/line on malformed input with sticky error, and supports return()", (a) => {
        const text = "---\nok: 1\n---\nbad: [1, 2\n---\nafter: 3\n";
        const it = ParseStream(text);
        const first = it.next();
        a.expect(first.done).toBe(false);
        a.expect(first.value).toEqual({ ok: 1 });

        a.expect(() => it.next()).toThrow({ type: SyntaxError, message: /document 2/ });
        a.expect(() => it.next()).toThrow({ type: SyntaxError, message: /document 2/ });

        const it2 = ParseStream("---\n1\n---\n2\n");
        a.expect(it2.next()).toEqual({ value: 1, done: false });
        a.expect(it2.return().done).toBe(true);
        a.expect(it2.next().done).toBe(true);
    });

    t.it("respects ParseStream options and rejects bad options", (a) => {
        const it = ParseStream("---\n9007199254740993\n", { bigint: true });
        a.expect(it.next()).toEqual({ value: 9007199254740993n, done: false });
        a.expect(it.next()).toEqual({ value: undefined, done: true });

        verify.rejectsAll(a, (opts) => ParseStream("a: 1\n", opts), [
            123,
            { bogus: true },
            { schema: "full" },
            { maxDepth: 999 },
            { bigint: 0 },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => ParseStream(x));
        verify.hostileArgs(a, (x) => ParseStream("a: 1\n", x));
        verify.prototypeIntegrity(a, () => {
            const it = ParseStream("---\na: 1\n---\nb: 2\n");
            while (!it.next().done) {}
        });
    });
});

m.fn("Stringify", (t) => {
    t.it("roundtrips gen.json() values cleanly through Parse", (a) => {
        verify.roundtrip(a, {
            encode: (val) => Stringify(val),
            decode: (txt) => Parse(txt),
            gen: gen.json({ maxDepth: 3 }),
            trials: 80,
            seed: 20260602,
            compare: (got, want) => a.deep(normalizeNegZero(got), normalizeNegZero(want)),
        });
    });

    t.it("roundtrips YAML-specific strings, BigInt, -0, large Numbers, NaN, and Infinity", (a) => {
        verify.roundtrip(a, {
            encode: (s) => Stringify({ s }),
            decode: (txt) => Parse(txt).s,
            gen: yamlSpecialStringGen,
            trials: 50,
            seed: 20260603,
        });

        const special = {
            negZero: -0,
            hugeNum: 1e20,
            posInf: Infinity,
            negInf: -Infinity,
            notNum: NaN,
            bigNeg: -5n,
            bigPos: 9007199254740993n,
        };
        const txt = Stringify(special);
        const back = Parse(txt, { bigint: true });
        a.expect(Object.is(back.negZero, -0)).toBe(true);
        a.expect(back.hugeNum).toBe(1e20);
        a.expect(typeof back.hugeNum).toBe("number");
        a.expect(back.posInf).toBe(Infinity);
        a.expect(back.negInf).toBe(-Infinity);
        a.expect(back.notNum).toBeNaN();
        a.expect(back.bigNeg).toBe(-5);
        a.expect(back.bigPos).toBe(9007199254740993n);
    });

    t.it("omits function object properties and emits null in arrays and top-level without leaking source", (a) => {
        function secretMarkerFn() {
            return "SECRET_FN_BODY";
        }
        const objOut = Stringify({ keep: 1, dropFn: secretMarkerFn, undefVal: undefined });
        a.expect(objOut).not.toContain("SECRET_FN_BODY");
        a.expect(Parse(objOut)).toEqual({ keep: 1, undefVal: null });

        const arrOut = Stringify([1, secretMarkerFn, undefined, 2]);
        a.expect(arrOut).not.toContain("SECRET_FN_BODY");
        a.expect(Parse(arrOut)).toEqual([1, null, null, 2]);

        const topOut = Stringify(secretMarkerFn);
        a.expect(topOut).not.toContain("SECRET_FN_BODY");
        a.expect(Parse(topOut)).toBeNull();
    });

    t.it("supports indent, width, sortKeys, and flow options and rejects invalid option bags", (a) => {
        const obj = { z: 1, a: [10, 20], m: { b: 2, a: 3 } };

        const sorted = Stringify(obj, { sortKeys: true, indent: 4 });
        a.expect(sorted.indexOf("a:")).toBeLessThan(sorted.indexOf("m:"));
        a.expect(sorted.indexOf("m:")).toBeLessThan(sorted.indexOf("z:"));
        a.expect(Parse(sorted)).toEqual(obj);

        const flowed = Stringify({ list: [1, 2, 3], map: { x: 1, y: 2 } }, { flow: true });
        a.expect(flowed).toContain("[");
        a.expect(Parse(flowed)).toEqual({ list: [1, 2, 3], map: { x: 1, y: 2 } });

        const longText = "alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu";
        const folded = Stringify({ text: longText }, { width: 24 });
        a.expect(Parse(folded)).toEqual({ text: longText });

        const unfolded = Stringify({ text: longText }, { width: 0 });
        a.expect(Parse(unfolded)).toEqual({ text: longText });

        const cyclic = {};
        cyclic.self = cyclic;
        a.expect(() => Stringify(cyclic)).toThrow();

        verify.rejectsAll(a, (opts) => Stringify({ a: 1 }, opts), [
            { bogus: true },
            { indent: 0 },
            { indent: 11 },
            { width: -1 },
            { width: "80" },
            { sortKeys: 1 },
            { flow: "yes" },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => Stringify({ a: 1 }, x));
        verify.prototypeIntegrity(a, () => {
            Stringify({ a: [1, 2, { b: "ok" }] });
        });
    });
});

m.run();
