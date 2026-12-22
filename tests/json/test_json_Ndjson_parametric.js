// covers: contract dyna:json.Ndjson -- Pointer and Patch against saved documents, NDJSON buffer and stream forms
import "./data_pointer.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite, deepEqual } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { Pointer, Patch, Ndjson, ndjson } from "dyna:json";

const t = suite("json-pointer-vectors-parametric-Ndjson");
const D = load("json/pointer");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);

t.test("Ndjson.stringify/parse and ndjson() over any chunking", async (a) => {
    const docs = part(D.gets).map((g) => g[0]);
    const list = inputs("json/ndjson_batches", sanScale(150, 40), (rng, i) => ({ picks: Array.from({ length: rng.int(12) }, () => rng.u32()), chunks: Array.from({ length: 64 }, () => 1 + rng.int(i % 5 ? 90 : 3)) }));
    for (const [i, { picks, chunks }] of list.entries()) {
        const items = picks.map((w) => docs[w % docs.length]);
        const text = Ndjson.stringify(items);
        a.eq(text, items.map((v) => JSON.stringify(v) + "\n").join(""));
        a.ok(deepEqual(Ndjson.parse(text), items));
        a.ok(deepEqual(Ndjson.parse(text.replaceAll("\n", "\r\n") + "\n\n"), items), "CRLF and blanks");
        const bytes = new TextEncoder().encode(text);
        const stream = () => { let at = 0, turn = 0; return new ReadableStream({ pull(c) { if (at >= bytes.length) return c.close(); const n = chunks[turn++ % chunks.length]; c.enqueue(bytes.slice(at, at + n)); at += n; } }); };
        const got = [];
        for await (const v of ndjson(stream())) got.push(v);
        a.ok(deepEqual(got, items), "stream " + i);
        const batched = [];
        for await (const b of ndjson(stream(), { batch: true })) batched.push(...b);
        a.ok(deepEqual(batched, items), "batched " + i);
    }
});

await t.run();
