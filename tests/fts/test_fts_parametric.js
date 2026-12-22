// covers: contract dyna:fts.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { TermDictionary, Index } from "dyna:fts";

const t = suite("fts-parametric");
const tr = createTracker("fts");

t.test("TermDictionary build, get, has, prefix, fuzzy, serialize, open, lifecycle", async (a) => {
    const rng = makeRng(4701);
    const entries = [
        ["apple", 1], ["application", 2], ["apply", 3], ["banana", 4],
        ["band", 5], ["bandana", 6], ["cat", 7], ["café", 8], ["bigval", 1n << 60n],
    ];
    const td = await TermDictionary.build(entries);
    a.eq(td.size, entries.length);
    a.eq(td.closed, false);

    for (const [k, v] of entries) {
        a.eq(td.has(k), true);
        a.eq(td.get(k), v);
        tr.hit("roundtrip", "TermDictionary.get");
    }
    a.eq(td.has("missing"), false);
    a.eq(td.get("missing"), undefined);

    const pfx = td.prefix("app", { limit: 10 });
    a.deep(pfx, [["apple", 1], ["application", 2], ["apply", 3]]);
    a.eq(td.prefix("app", { limit: 2 }).length, 2);

    const fz = td.fuzzy("aple", { maxEdits: 1, transpositions: true, limit: 5 });
    a.ok(fz.some(([term, _v, d]) => term === "apple" && d === 1));
    const fzSwap = td.fuzzy("appel", { maxEdits: 1, transpositions: true });
    a.ok(fzSwap.some(([term, _v, d]) => term === "apple" && d === 1));

    const img = td.serialize();
    const td2 = await TermDictionary.open(img);
    a.eq(td2.size, td.size);
    a.eq(td2.get("bigval"), 1n << 60n);
    a.eq(td2.get("café"), 8);
    td2[Symbol.dispose]();
    a.eq(td2.closed, true);
    td.close();
    a.eq(td.closed, true);
    a.throws(() => td.get("apple"), TypeError);

    await a.rejects(() => TermDictionary.build([["a", 1], ["a", 2]]), TypeError);
    await a.rejects(() => TermDictionary.open(new Uint8Array([1, 2, 3])), SyntaxError);
    tr.hitN("edge", 12, "TermDictionary");

    const randEntries = [];
    const seen = new Set();
    const nTerms = sanScale(260, 100);
    for (let i = 0; i < nTerms; i++) {
        const w = "w" + String(i).padStart(4, "0") + "_" + rng.ascii(4).replace(/[^a-z]/g, "a");
        if (!seen.has(w)) {
            seen.add(w);
            randEntries.push([w, i * 3]);
        }
    }
    const rtd = await TermDictionary.build(randEntries);
    for (const [k, v] of randEntries) {
        a.eq(rtd.get(k), v);
        tr.hit("random", "TermDictionary.lookup");
    }
    rtd.close();
});

t.test("Index multi-field BM25 add, commit, merge, remove, search queries, serialize, open", async (a) => {
    const idx = new Index({ title: { weight: 2.0 }, body: { weight: 1.0 } }, { k1: 1.2, b: 0.75 });
    a.deep(idx.fields, ["title", "body"]);
    a.eq(idx.docCount, 0);
    a.eq(idx.segmentCount, 0);
    a.eq(idx.pendingCount, 0);
    a.eq(idx.closed, false);

    idx.add({ id: "d1", title: "Quick Brown Fox", body: "jumps over the lazy dog" });
    idx.add({ id: "d2", title: "Lazy Dog", body: "sleeps in the warm sun" });
    idx.add({ id: "d3", title: "Fox News", body: "quick update on search engines" });
    a.eq(idx.pendingCount, 3);
    await idx.commit();
    a.eq(idx.docCount, 3);
    a.eq(idx.segmentCount, 1);
    a.eq(idx.pendingCount, 0);

    idx.add({ id: "d4", title: "Engine Guide", body: "full text search with BM25 ranking" });
    await idx.commit();
    a.eq(idx.docCount, 4);
    a.eq(idx.segmentCount, 2);

    const h1 = idx.search("fox");
    a.ok(h1.length === 2 && h1[0].score > 0);
    const hAnd = idx.search("quick fox", { operator: "and" });
    a.eq(hAnd.length, 2);
    const hField = idx.search("title:engine");
    a.eq(hField.length, 1);
    a.eq(hField[0].id, "d4");
    const hPfx = idx.search("eng*");
    a.ok(hPfx.length >= 2);
    const hFuz = idx.search("engnie~1");
    a.ok(hFuz.length >= 1);
    const hNot = idx.search("fox -news");
    a.eq(hNot.length, 1);
    a.eq(hNot[0].id, "d1");
    const hQuote = idx.search('"brown fox"');
    a.eq(hQuote.length, 1);
    a.eq(hQuote[0].id, "d1");

    idx.remove("d3");
    a.eq(idx.docCount, 3);
    a.eq(idx.search("news").length, 0);
    await idx.merge();
    a.eq(idx.segmentCount, 1);
    a.eq(idx.docCount, 3);

    const bytes = idx.serialize();
    const idx2 = await Index.open(bytes);
    a.eq(idx2.docCount, 3);
    a.deep(idx2.search("title:engine").map((h) => h.id), ["d4"]);
    idx2.dispose();
    a.eq(idx2.closed, true);

    idx.close();
    a.eq(idx.closed, true);
    a.throws(() => idx.search("fox"), TypeError);
    a.throws(() => new Index({ id: {} }), Error);
    tr.hitN("roundtrip", 20, "Index.core");

    const rng = makeRng(4702);
    const vocab = ["alpha", "beta", "gamma", "delta", "omega", "vector", "matrix", "search", "index", "token"];
    const ridx = new Index({ text: { weight: 1 } });
    const docs = [];
    for (let i = 0; i < 60; i++) {
        const words = Array.from({ length: 4 }, () => rng.pick(vocab));
        docs.push({ id: "doc" + i, words });
        ridx.add({ id: "doc" + i, text: words.join(" ") });
    }
    await ridx.commit();
    for (let i = 0; i < sanScale(220, 80); i++) {
        const q = rng.pick(vocab);
        const hits = ridx.search(q, { limit: 100 });
        const wantIds = new Set(docs.filter((d) => d.words.includes(q)).map((d) => d.id));
        a.eq(hits.length, wantIds.size);
        for (const h of hits) a.ok(wantIds.has(h.id));
        tr.hit("random", "Index.search");
    }
    ridx.close();
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
