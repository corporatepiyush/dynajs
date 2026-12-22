// covers: contract dyna:json.* -- function-level contract for Pointer (RFC 6901), Patch (RFC 6902), Ndjson, and streaming ndjson(), with roundtrip properties, stateful model, hostile args, and prototype integrity
import { describeModule, gen, match, verify } from "dyna:test";
import { ndjson, Pointer, Patch, Ndjson } from "dyna:json";

const m = describeModule("dyna:json");

const RFC6901_DOC = {
    foo: ["bar", "baz"],
    "": 0,
    "a/b": 1,
    "c%d": 2,
    "e^f": 3,
    "g|h": 4,
    "i\\j": 5,
    "k\"l": 6,
    " ": 7,
    "m~n": 8,
};

const tokenGen = {
    generate(rng) {
        const pieces = ["~", "/", "~0", "~1", "a", "0", "foo", " ", "日本語", "~~", "//", "~01"];
        const len = rng.int(0, 6);
        let s = "";
        for (let i = 0; i < len; i++) s += rng.pick(pieces);
        return s;
    },
    shrink(s) {
        if (!s || s.length === 0) return [];
        return ["", s.slice(0, Math.floor(s.length / 2)), s.slice(1)];
    },
};

const jsonValueGen = {
    generate(rng, depth = 0) {
        const pick = rng.int(0, depth >= 2 ? 3 : 5);
        if (pick === 0) return null;
        if (pick === 1) return rng.bool(0.5);
        if (pick === 2) return rng.int(-10000, 10000);
        if (pick === 3) return rng.ascii(0, 12);
        if (pick === 4) {
            const n = rng.int(0, 4);
            const arr = [];
            for (let i = 0; i < n; i++) arr.push(this.generate(rng, depth + 1));
            return arr;
        }
        const n = rng.int(0, 4);
        const obj = {};
        for (let i = 0; i < n; i++) obj["k" + i] = this.generate(rng, depth + 1);
        return obj;
    },
    shrink(v) {
        if (Array.isArray(v) && v.length > 0) return [[], v.slice(0, Math.floor(v.length / 2))];
        return [];
    },
};

function makeChunkedStream(chunks) {
    let i = 0;
    return new ReadableStream({
        pull(controller) {
            if (i < chunks.length) controller.enqueue(chunks[i++]);
            else controller.close();
        },
    });
}

function makeLineSource(text, step = 7) {
    const bytes = new TextEncoder().encode(text);
    let pos = 0;
    return {
        read(buf) {
            if (pos >= bytes.length) return 0;
            const n = Math.min(step, buf.byteLength, bytes.length - pos);
            buf.set(bytes.subarray(pos, pos + n), 0);
            pos += n;
            return n;
        },
    };
}

m.fn("ndjson", (t) => {
    t.it("streams NDJSON from chunked ReadableStream (bytes and strings) and LineSource, skipping blank lines", async (a) => {
        const enc = new TextEncoder();
        const raw = "{\"a\":1}\r\n\n[2,3]\n  \n\"ok\"\n";
        const u8 = enc.encode(raw);
        const streamBytes = makeChunkedStream([u8.subarray(0, 5), u8.subarray(5, 13), u8.subarray(13)]);
        const got1 = [];
        for await (const v of ndjson(streamBytes)) got1.push(v);
        a.expect(got1).toEqual([{ a: 1 }, [2, 3], "ok"]);

        const streamStr = makeChunkedStream(["1\n2", "\n\n3\n"]);
        const got2 = [];
        for await (const v of ndjson(streamStr, { batch: false })) got2.push(v);
        a.expect(got2).toEqual([1, 2, 3]);

        const got3 = [];
        for await (const v of ndjson(makeLineSource(raw, 4))) got3.push(v);
        a.expect(got3).toEqual([{ a: 1 }, [2, 3], "ok"]);
    });

    t.it("supports batch:true, rejects malformed line with 1-based line number, and resumes cleanly", async (a) => {
        const text = "{\"ok\":1}\n{bad}\n{\"ok\":2}\n";
        const it = ndjson(makeLineSource(text, 64), { batch: true });
        const first = await it.next();
        a.expect(first.done).toBe(false);
        a.expect(first.value).toEqual([{ ok: 1 }]);

        await a.rejects(() => it.next(), { type: SyntaxError, message: /2/ });

        const after = await it.next();
        a.expect(after.done).toBe(false);
        a.expect(after.value).toEqual([{ ok: 2 }]);
        const end = await it.next();
        a.expect(end.done).toBe(true);
    });

    t.it("rejects hostile arguments and preserves prototype integrity", async (a) => {
        verify.hostileArgs(a, (x) => ndjson(x));
        verify.prototypeIntegrity(a, () => {
            ndjson(makeLineSource("1\n"));
        });
    });
});

m.cls("Pointer", (c) => {
    c.fn("get", (t) => {
        t.param("RFC 6901 section 5 evaluation matrix", [
            { ptr: "", want: RFC6901_DOC },
            { ptr: "/foo", want: ["bar", "baz"] },
            { ptr: "/foo/0", want: "bar" },
            { ptr: "/", want: 0 },
            { ptr: "/a~1b", want: 1 },
            { ptr: "/c%d", want: 2 },
            { ptr: "/e^f", want: 3 },
            { ptr: "/g|h", want: 4 },
            { ptr: "/i\\j", want: 5 },
            { ptr: "/k\"l", want: 6 },
            { ptr: "/ ", want: 7 },
            { ptr: "/m~0n", want: 8 },
        ], (a, row) => {
            a.expect(Pointer.get(RFC6901_DOC, row.ptr)).toEqual(row.want);
        });

        t.it("decodes ~1 before ~0 so ~01 resolves to literal ~1, not /", (a) => {
            const doc = { "~1": "tilde-one", "/": "slash" };
            a.expect(Pointer.get(doc, "/~01")).toBe("tilde-one");
            a.expect(Pointer.get(doc, "/~1")).toBe("slash");
        });

        t.it("throws on missing paths, leading-zero array indices, out-of-range indices, and invalid syntax", (a) => {
            verify.boundaries(a, [
                "/missing",
                "/foo/2",
                "/foo/-1",
                "/foo/01",
                "/foo/-",
                "no-leading-slash",
                "/bad~2escape",
            ], (ptr) => {
                a.expect(() => Pointer.get(RFC6901_DOC, ptr)).toThrow();
            });
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => Pointer.get(RFC6901_DOC, x));
            verify.prototypeIntegrity(a, () => {
                Pointer.get(RFC6901_DOC, "/foo/0");
            });
        });
    });

    c.fn("has", (t) => {
        t.param("presence checks", [
            { ptr: "", want: true },
            { ptr: "/foo/1", want: true },
            { ptr: "/a~1b", want: true },
            { ptr: "/m~0n", want: true },
            { ptr: "/missing", want: false },
            { ptr: "/foo/99", want: false },
            { ptr: "/foo/-", want: false },
        ], (a, row) => {
            a.expect(Pointer.has(RFC6901_DOC, row.ptr)).toBe(row.want);
        });

        t.it("throws on syntactically invalid pointer and handles hostile args", (a) => {
            a.expect(() => Pointer.has(RFC6901_DOC, "bad")).toThrow();
            a.expect(() => Pointer.has(RFC6901_DOC, "/~9")).toThrow();
            a.expect(() => Pointer.has(RFC6901_DOC, "/foo/01")).toThrow(TypeError);
            verify.hostileArgs(a, (x) => Pointer.has(RFC6901_DOC, x));
        });
    });

    c.fn("set", (t) => {
        t.it("mutates objects and arrays in place with RFC 6902 add semantics and returns doc", (a) => {
            const doc = { a: { b: 1 }, arr: [10, 20] };
            const ret1 = Pointer.set(doc, "/a/c", 2);
            a.expect(ret1).toBe(doc);
            a.expect(doc.a.c).toBe(2);

            Pointer.set(doc, "/arr/-", 30);
            Pointer.set(doc, "/arr/1", 15);
            a.expect(doc.arr).toEqual([10, 15, 20, 30]);

            a.expect(Pointer.set(doc, "", { replaced: true })).toEqual({ replaced: true });
            a.expect(() => Pointer.set(doc, "/missing/child", 1)).toThrow();
            a.expect(() => Pointer.set(doc, "/arr/99", 1)).toThrow();
        });

        t.it("verifies Pointer.set/remove/get/has statefully against a JS object model", (a) => {
            verify.stateMachine(a, {
                create: () => ({ a: 1, b: 2 }),
                model: () => new Map([["a", 1], ["b", 2]]),
                trials: 12,
                steps: 25,
                seed: 6901,
                commands: [
                    {
                        name: "set",
                        run(sut, ref, rng) {
                            const k = "k" + rng.int(0, 6);
                            const v = rng.int(-50, 50);
                            Pointer.set(sut, "/" + k, v);
                            ref.set(k, v);
                        },
                    },
                    {
                        name: "remove",
                        run(sut, ref, rng) {
                            const keys = [...ref.keys()];
                            if (keys.length === 0) return;
                            const k = rng.pick(keys);
                            Pointer.remove(sut, "/" + k);
                            ref.delete(k);
                        },
                    },
                    {
                        name: "has_and_get",
                        run(sut, ref, rng, asrt) {
                            const k = "k" + rng.int(0, 6);
                            const ptr = "/" + k;
                            asrt.eq(Pointer.has(sut, ptr), ref.has(k));
                            if (ref.has(k)) asrt.eq(Pointer.get(sut, ptr), ref.get(k));
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.eq(Object.keys(sut).length, ref.size);
                    for (const [k, v] of ref) asrt.eq(sut[k], v);
                },
            });
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => Pointer.set({ a: 1 }, x, 2));
            verify.prototypeIntegrity(a, () => {
                const d = { x: 1 };
                try { Pointer.set(d, "/__proto__/polluted", true); } catch {}
            });
        });
    });

    c.fn("remove", (t) => {
        t.it("removes object properties and splices array elements in place, throwing on missing target", (a) => {
            const doc = { a: 1, b: 2, arr: ["x", "y", "z"] };
            const ret = Pointer.remove(doc, "/a");
            a.expect(ret).toBe(doc);
            a.expect(doc).toEqual({ b: 2, arr: ["x", "y", "z"] });

            Pointer.remove(doc, "/arr/1");
            a.expect(doc.arr).toEqual(["x", "z"]);

            a.expect(() => Pointer.remove(doc, "/missing")).toThrow();
            a.expect(() => Pointer.remove(doc, "/arr/9")).toThrow();
            a.expect(() => Pointer.remove(doc, "")).toThrow();
            verify.hostileArgs(a, (x) => Pointer.remove({ a: 1 }, x));
        });
    });

    c.fn("escape", (t) => {
        t.param("RFC 6901 escaping rules", [
            { raw: "plain", want: "plain" },
            { raw: "a/b", want: "a~1b" },
            { raw: "m~n", want: "m~0n" },
            { raw: "~/", want: "~0~1" },
            { raw: "~0/~1", want: "~00~1~01" },
            { raw: "", want: "" },
        ], (a, row) => {
            a.expect(Pointer.escape(row.raw)).toBe(row.want);
        });

        t.it("handles hostile arguments", (a) => {
            verify.hostileArgs(a, (x) => Pointer.escape(x));
        });
    });

    c.fn("unescape", (t) => {
        t.property("roundtrip: unescape(escape(token)) === token",
            { seed: 777, trials: 100, shrink: true },
            [tokenGen],
            (a, tok) => {
                a.eq(Pointer.unescape(Pointer.escape(tok)), tok);
            }
        );

        t.it("throws on invalid tilde escape sequences and handles hostile args", (a) => {
            verify.boundaries(a, ["~", "abc~", "~2", "a~xb", "~0~"], (bad) => {
                a.expect(() => Pointer.unescape(bad)).toThrow();
            });
            verify.hostileArgs(a, (x) => Pointer.unescape(x));
        });
    });
});

m.cls("Patch", (c) => {
    c.fn("apply", (t) => {
        t.param("RFC 6902 Appendix A operations matrix", [
            {
                name: "add object member",
                doc: { foo: "bar" },
                ops: [{ op: "add", path: "/baz", value: "qux" }],
                want: { foo: "bar", baz: "qux" },
            },
            {
                name: "add array element",
                doc: { foo: ["bar", "baz"] },
                ops: [{ op: "add", path: "/foo/1", value: "qux" }],
                want: { foo: ["bar", "qux", "baz"] },
            },
            {
                name: "remove object member",
                doc: { baz: "qux", foo: "bar" },
                ops: [{ op: "remove", path: "/baz" }],
                want: { foo: "bar" },
            },
            {
                name: "replace value",
                doc: { baz: "qux", foo: "bar" },
                ops: [{ op: "replace", path: "/baz", value: "boo" }],
                want: { baz: "boo", foo: "bar" },
            },
            {
                name: "move value",
                doc: { foo: { bar: "baz", waldo: "fred" }, qux: { corge: "grault" } },
                ops: [{ op: "move", from: "/foo/waldo", path: "/qux/thud" }],
                want: { foo: { bar: "baz" }, qux: { corge: "grault", thud: "fred" } },
            },
            {
                name: "copy value",
                doc: { foo: { bar: "baz" } },
                ops: [{ op: "copy", from: "/foo/bar", path: "/copied" }],
                want: { foo: { bar: "baz" }, copied: "baz" },
            },
            {
                name: "test value succeeds",
                doc: { baz: "qux", foo: ["a", 2, "c"] },
                ops: [
                    { op: "test", path: "/baz", value: "qux" },
                    { op: "test", path: "/foo/1", value: 2 },
                ],
                want: { baz: "qux", foo: ["a", 2, "c"] },
            },
        ], (a, row) => {
            const snap = structuredClone(row.doc);
            const out = Patch.apply(row.doc, row.ops);
            a.expect(out).toEqual(row.want);
            a.expect(row.doc).toEqual(snap);
        });

        t.it("uses copy-on-write for plain data, shares non-plain refs, and stays atomic on failure", (a) => {
            const dt = new Date(1700000000000);
            const orig = { a: { b: 1 }, d: dt, list: [1, 2] };
            const res = Patch.apply(orig, [
                { op: "replace", path: "/a/b", value: 99 },
                { op: "add", path: "/list/-", value: 3 },
            ]);
            a.expect(orig.a.b).toBe(1);
            a.expect(orig.list).toEqual([1, 2]);
            a.expect(res.a.b).toBe(99);
            a.expect(res.list).toEqual([1, 2, 3]);
            a.expect(res.d).toBe(dt);

            a.expect(() => Patch.apply(orig, [
                { op: "replace", path: "/a/b", value: 500 },
                { op: "test", path: "/a/b", value: 1 },
            ])).toThrow();
            a.expect(orig.a.b).toBe(1);
        });

        t.it("rejects malformed patch operations, unknown ops, self-descendant move, and hostile args", (a) => {
            verify.boundaries(a, [
                [{ op: "unknown", path: "/a" }],
                [{ op: "add", path: "/a" }],
                [{ op: "move", path: "/a" }],
                [{ op: "move", from: "/a", path: "/a/b" }],
                [{ op: "remove", path: "/nonexistent" }],
                [{ op: "replace", path: "/nonexistent", value: 1 }],
                [{ op: "copy", from: "/missing", path: "/x" }],
            ], (ops) => {
                a.expect(() => Patch.apply({ a: { b: 1 } }, ops)).toThrow();
            });
            verify.hostileArgs(a, (x) => Patch.apply({ a: 1 }, x));
            verify.prototypeIntegrity(a, () => {
                try { Patch.apply({}, [{ op: "add", path: "/__proto__/polluted", value: 1 }]); } catch {}
            });
        });

        t.property("add then remove on a fresh key is identity on plain objects",
            { seed: 6902, trials: 60, shrink: true },
            [jsonValueGen],
            (a, val) => {
                const doc = { keep: 1 };
                const res = Patch.apply(doc, [
                    { op: "add", path: "/temp", value: val },
                    { op: "test", path: "/temp", value: val },
                    { op: "remove", path: "/temp" },
                ]);
                a.deep(res, doc);
            }
        );
    });
});

m.cls("Ndjson", (c) => {
    c.fn("parse", (t) => {
        t.it("parses LF/CRLF lines, skips blank lines, and reports 1-based line number on SyntaxError", (a) => {
            a.expect(Ndjson.parse("")).toEqual([]);
            a.expect(Ndjson.parse("\n\r\n   \n")).toEqual([]);
            a.expect(Ndjson.parse("{\"a\":1}\r\n\n[2,3]\ntrue\n")).toEqual([{ a: 1 }, [2, 3], true]);
            a.expect(() => Ndjson.parse("1\n2\n{broken}\n4\n")).toThrow({ type: SyntaxError, message: /3/ });
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => Ndjson.parse(x));
            verify.prototypeIntegrity(a, () => {
                Ndjson.parse("{\"a\":1}\n");
            });
        });
    });

    c.fn("stringify", (t) => {
        t.it("writes one compact JSON line per item with trailing newline and rejects non-JSON items naming index", (a) => {
            a.expect(Ndjson.stringify([])).toBe("");
            a.expect(Ndjson.stringify([{ a: 1 }, [2, 3], "x", null])).toBe("{\"a\":1}\n[2,3]\n\"x\"\nnull\n");
            a.expect(() => Ndjson.stringify([1, undefined, 3])).toThrow({ type: TypeError, message: /2/ });
            a.expect(() => Ndjson.stringify([1, () => {}])).toThrow({ type: TypeError, message: /2/ });
            const cyc = {};
            cyc.self = cyc;
            a.expect(() => Ndjson.stringify([cyc])).toThrow(TypeError);
        });

        t.property("roundtrip: Ndjson.parse(Ndjson.stringify(items)) === items",
            { seed: 8080, trials: 80, shrink: true },
            [gen.array(jsonValueGen, { min: 0, max: 12 })],
            (a, items) => {
                const text = Ndjson.stringify(items);
                const parsed = Ndjson.parse(text);
                a.deep(parsed, items);
            }
        );

        t.it("matches reference serializer differentially", (a) => {
            verify.differential(a, {
                impl: (items) => Ndjson.stringify(items),
                oracle: (items) => (items.length === 0 ? "" : items.map((x) => JSON.stringify(x)).join("\n") + "\n"),
                gen: gen.array(jsonValueGen, { min: 0, max: 10 }),
                trials: 60,
                seed: 31415,
            });
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => Ndjson.stringify(x));
            verify.prototypeIntegrity(a, () => {
                Ndjson.stringify([{ ok: true }]);
            });
        });
    });
});

m.run();
