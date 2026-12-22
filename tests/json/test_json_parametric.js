// covers: contract dyna:json.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { ndjson, Pointer, Patch, Ndjson } from "dyna:json";

const t = suite("json-parametric");
const tr = createTracker("json");

t.test("Pointer: escape, unescape, get, has, set, remove (RFC 6901)", (a) => {
    const rng = makeRng(1801);
    const tokens = ["", "a", "a/b", "m~n", "~0", "~1", "a~b/c~d/e", "0", "-"];
    for (const tok of tokens) {
        const esc = Pointer.escape(tok);
        a.eq(Pointer.unescape(esc), tok);
        tr.hit("roundtrip", "Pointer.escape");
    }
    a.throws(() => Pointer.unescape("~2"), Error);
    a.throws(() => Pointer.unescape("abc~"), Error);

    const doc = { foo: ["bar", "baz"], "": 0, "a/b": 1, "c%d": 2, "m~n": 8, nested: { x: [10, 20] } };
    a.deep(Pointer.get(doc, ""), doc);
    a.deep(Pointer.get(doc, "/foo"), ["bar", "baz"]);
    a.eq(Pointer.get(doc, "/foo/0"), "bar");
    a.eq(Pointer.get(doc, "/"), 0);
    a.eq(Pointer.get(doc, "/a~1b"), 1);
    a.eq(Pointer.get(doc, "/m~0n"), 8);
    a.eq(Pointer.has(doc, "/foo/1"), true);
    a.eq(Pointer.has(doc, "/foo/2"), false);
    a.eq(Pointer.has(doc, "/missing"), false);
    a.throws(() => Pointer.get(doc, "/missing"), Error);
    a.throws(() => Pointer.get(doc, "/foo/99"), Error);

    const mut = { a: [1, 2], b: {} };
    a.eq(Pointer.set(mut, "/a/-", 3), mut);
    a.deep(mut.a, [1, 2, 3]);
    Pointer.set(mut, "/a/1", 99);
    a.deep(mut.a, [1, 99, 2, 3]);
    Pointer.set(mut, "/b/k", "v");
    a.eq(mut.b.k, "v");
    Pointer.remove(mut, "/a/1");
    a.deep(mut.a, [1, 2, 3]);
    Pointer.remove(mut, "/b/k");
    a.eq(Pointer.has(mut, "/b/k"), false);
    tr.hitN("edge", 14, "Pointer");

    const iters = sanScale(160, 60);
    for (let i = 0; i < iters; i++) {
        const key = `${rng.ascii(rng.range(1, 8))}/${rng.ascii(rng.range(0, 5))}~${i}`;
        const ptr = "/" + Pointer.escape(key);
        const obj = {};
        const val = rng.range(-1000, 1000);
        Pointer.set(obj, ptr, val);
        a.eq(Pointer.has(obj, ptr), true);
        a.eq(Pointer.get(obj, ptr), val);
        Pointer.remove(obj, ptr);
        a.eq(Pointer.has(obj, ptr), false);
        tr.hitN("random", 2, "Pointer.cycle");
    }
});

t.test("Patch.apply: all 6 RFC 6902 ops, immutability, rollback on test failure", (a) => {
    const rng = makeRng(1802);
    const orig = { a: "foo", arr: [1, 2, 3], obj: { x: 10 } };
    const snap = JSON.stringify(orig);

    const out = Patch.apply(orig, [
        { op: "test", path: "/a", value: "foo" },
        { op: "add", path: "/b", value: "bar" },
        { op: "replace", path: "/a", value: "baz" },
        { op: "copy", from: "/obj/x", path: "/copied" },
        { op: "move", from: "/b", path: "/moved" },
        { op: "remove", path: "/arr/1" },
        { op: "add", path: "/arr/-", value: 99 },
    ]);
    a.eq(JSON.stringify(orig), snap, "Patch.apply must not mutate input");
    a.deep(out, { a: "baz", arr: [1, 3, 99], obj: { x: 10 }, copied: 10, moved: "bar" });

    a.throws(() => Patch.apply(orig, [
        { op: "replace", path: "/a", value: "changed" },
        { op: "test", path: "/a", value: "wrong" },
    ]), Error);
    a.eq(JSON.stringify(orig), snap);
    a.throws(() => Patch.apply(orig, [{ op: "remove", path: "/nope" }]), Error);
    a.throws(() => Patch.apply(orig, [{ op: "bogus", path: "/a" }]), Error);
    tr.hitN("edge", 6, "Patch.apply");

    const iters = sanScale(120, 45);
    for (let i = 0; i < iters; i++) {
        const base = { k0: rng.int(100), arr: [rng.int(50), rng.int(50)] };
        const v1 = rng.int(1000);
        const v2 = rng.int(1000);
        const res = Patch.apply(base, [
            { op: "test", path: "/k0", value: base.k0 },
            { op: "add", path: "/k1", value: v1 },
            { op: "replace", path: "/arr/0", value: v2 },
            { op: "copy", from: "/k1", path: "/k2" },
        ]);
        a.eq(res.k1, v1);
        a.eq(res.k2, v1);
        a.eq(res.arr[0], v2);
        a.eq(base.k1, undefined);
        tr.hit("random", "Patch.apply");
    }
});

t.test("Ndjson.parse / stringify and streaming ndjson() (ReadableStream & LineSource, batch)", async (a) => {
    const rng = makeRng(1803);
    const items = [1, "hello", true, null, [1, 2], { a: "b", n: 3 }];
    const text = Ndjson.stringify(items);
    a.ok(text.endsWith("\n"));
    a.deep(Ndjson.parse(text), items);
    a.deep(Ndjson.parse("\n\r\n" + text + "\n\n"), items);
    a.throws(() => Ndjson.parse('{"a":1}\n{bad}\n'), SyntaxError);
    a.throws(() => Ndjson.stringify([1, () => {}]), TypeError);
    tr.hitN("roundtrip", 5, "Ndjson");

    const bytes = new TextEncoder().encode('{"i":1}\r\n\n{"i":2}\n{"i":3}');
    const makeStream = (chunkSize) => new ReadableStream({
        start(ctrl) {
            for (let p = 0; p < bytes.length; p += chunkSize) {
                ctrl.enqueue(bytes.subarray(p, Math.min(bytes.length, p + chunkSize)));
            }
            ctrl.close();
        },
    });
    for (const cs of [1, 2, 5, 16, 100]) {
        const got = [];
        for await (const v of ndjson(makeStream(cs))) got.push(v);
        a.deep(got, [{ i: 1 }, { i: 2 }, { i: 3 }]);
        tr.hit("roundtrip", "ndjson.stream");
    }

    const batched = [];
    for await (const b of ndjson(makeStream(64), { batch: true })) batched.push(...b);
    a.deep(batched, [{ i: 1 }, { i: 2 }, { i: 3 }]);

    let pos = 0, closed = false;
    const lineSrc = {
        async read(buf) {
            if (pos >= bytes.length) return 0;
            const n = Math.min(buf.length, 4, bytes.length - pos);
            buf.set(bytes.subarray(pos, pos + n));
            pos += n;
            return n;
        },
        close() { closed = true; },
    };
    const fromSrc = [];
    for await (const v of ndjson(lineSrc)) fromSrc.push(v);
    a.deep(fromSrc, [{ i: 1 }, { i: 2 }, { i: 3 }]);
    a.eq(closed, true);

    const badStream = new ReadableStream({
        start(ctrl) {
            ctrl.enqueue('{"ok":1}\n{broken}\n{"ok":2}\n');
            ctrl.close();
        },
    });
    const it = ndjson(badStream);
    a.deep((await it.next()).value, { ok: 1 });
    await a.rejects(() => it.next(), SyntaxError);
    a.deep((await it.next()).value, { ok: 2 });
    tr.hitN("edge", 5, "ndjson.resume");

    const iters = sanScale(100, 40);
    for (let i = 0; i < iters; i++) {
        const arr = Array.from({ length: rng.range(1, 6) }, (_, j) => ({ id: j, s: rng.ascii(rng.range(0, 10)) }));
        a.deep(Ndjson.parse(Ndjson.stringify(arr)), arr);
        tr.hit("random", "Ndjson.roundtrip");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
