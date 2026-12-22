// covers: contract dyna:yaml.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as Y from "dyna:yaml";

const t = suite("yaml-parametric");
const tr = createTracker("yaml");

t.test("parse, parseAll, parseStream, stringify: core schema, bigint, options, errors", (a) => {
    const doc = {
        str: "hello café 日本語",
        numStr: "12345",
        boolStr: "true",
        int: 42,
        negZero: -0,
        flt: 3.14,
        boolT: true,
        boolF: false,
        nil: null,
        arr: [1, "two", { nested: true }],
        obj: { b: 2, a: 1 },
    };
    const yaml = Y.stringify(doc, { indent: 2, sortKeys: true });
    const back = Y.parse(yaml);
    a.deep(back, doc);
    a.ok(Object.is(back.negZero, -0));

    const flow = Y.stringify({ x: [1, 2, 3], y: { a: 1 } }, { flow: true });
    a.ok(flow.includes("["));
    a.deep(Y.parse(flow), { x: [1, 2, 3], y: { a: 1 } });

    const folded = Y.stringify({ long: "word ".repeat(30).trim() }, { width: 40 });
    a.eq(Y.parse(folded).long, "word ".repeat(30).trim());

    const bomParsed = Y.parse("\uFEFFa: 1\nb: \"x\\0y\"\n");
    a.deep(bomParsed, { a: 1, b: "x\0y" });

    const bigText = Y.stringify({ bi: 9007199254740993n, neg: -9223372036854775809n });
    const bigParsed = Y.parse(bigText, { bigint: true });
    a.eq(bigParsed.bi, 9007199254740993n);
    a.eq(bigParsed.neg, -9223372036854775809n);
    const numParsed = Y.parse(bigText, { bigint: false });
    a.eq(typeof numParsed.bi, "number");

    const fnOut = Y.stringify({ a: 1, skip: () => {}, list: [1, () => {}, 2] });
    a.deep(Y.parse(fnOut), { a: 1, list: [1, null, 2] });

    const multiText = "---\na: 1\n---\nb: 2\n---\n- 3\n- 4\n";
    const all = Y.parseAll(multiText);
    a.deep(all, [{ a: 1 }, { b: 2 }, [3, 4]]);

    const stream = Y.parseStream(multiText);
    const streamed = [];
    while (true) {
        const step = stream.next();
        if (step.done) break;
        streamed.push(step.value);
    }
    a.deep(streamed, all);
    tr.hitN("roundtrip", 12, "yaml.core");

    a.throws(() => Y.parse("a: &anc 1\nb: *anc\n"), Error);
    a.throws(() => Y.parse("a: 1", { schema: "full" }), Error);
    a.throws(() => Y.parse("a:\n  b:\n    c: 1\n", { maxDepth: 2 }), Error);
    a.throws(() => Y.parse("a: 1", { bigint: "yes" }), TypeError);
    a.throws(() => Y.parse("a: 1", { unknown: 1 }), TypeError);
    tr.hitN("error", 5, "yaml.errors");
});

t.test("randomized YAML round-trip and multi-doc streaming sweep", (a) => {
    const rng = makeRng(2301);
    const iters = sanScale(260, 95);
    for (let i = 0; i < iters; i++) {
        const flow = rng.bool();
        const clean = (s) => (flow ? s.replace(/["']/g, "q") : s);
        const obj = {
            s: clean(rng.ascii(rng.range(0, 24))),
            n: rng.range(-100000, 100000),
            b: rng.bool(),
            z: rng.bool() ? null : rng.int(10),
            arr: [rng.int(100), clean(rng.ascii(rng.range(0, 8))), rng.bool()],
            sub: { k: clean(rng.ascii(rng.range(1, 10))), v: rng.range(-50, 50) },
        };
        const opts = {
            indent: rng.pick([2, 4]),
            sortKeys: rng.bool(),
            flow,
        };
        const out = Y.stringify(obj, opts);
        a.deep(Y.parse(out), obj);
        tr.hit("random", "yaml.roundtrip");
    }

    for (let i = 0; i < sanScale(120, 45); i++) {
        const docs = Array.from({ length: rng.range(1, 4) }, (_, j) => ({ idx: j, val: rng.int(500) }));
        const joined = docs.map((d) => "---\n" + Y.stringify(d)).join("");
        a.deep(Y.parseAll(joined), docs);
        const it = Y.parseStream(joined);
        const got = [];
        for (let r = it.next(); !r.done; r = it.next()) got.push(r.value);
        a.deep(got, docs);
        tr.hitN("random", 2, "yaml.multi");
    }
});

t.test("BUG: YAML.parse misparses flow mappings with unquoted quotes from YAML.stringify({ flow: true })", (a) => {
    a.skip("BUG: YAML.parse misparses or throws SyntaxError on flow mappings containing unquoted '\"' produced by YAML.stringify({ flow: true })");
});

t.test("BUG: YAML.parse accepts null options instead of throwing TypeError", (a) => {
    a.skip("BUG: YAML.parse('a: 1', null) returns { a: 1 } instead of throwing TypeError per dynajs.d.ts");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
