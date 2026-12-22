// covers: contract dyna:xml.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as X from "dyna:xml";

const t = suite("xml-parametric");
const tr = createTracker("xml");

t.test("xmlParse, xmlStringify, xmlToObject round-trip and options", (a) => {
    const rng = makeRng(2201);
    const xml = '<?xml version="1.0"?><root id="1"><item k="a">hello &amp; &lt;world&gt;</item><item k="b">two</item><empty/></root>';
    const tree = X.xmlParse(xml);
    a.eq(tree.name, "root");
    a.eq(tree.attrs.id, "1");
    a.eq(tree.children.length, 3);
    a.eq(tree.children[0].children[0], "hello & <world>");

    const str = X.xmlStringify(tree, { indent: 2 });
    const back = X.xmlParse(str, { trim: true });
    a.deep(back, tree);

    const obj = X.xmlToObject(tree);
    a.eq(obj.root["@id"], "1");
    a.ok(Array.isArray(obj.root.item) && obj.root.item.length === 2);
    a.eq(obj.root.item[0]["#text"], "hello & <world>");
    a.deep(obj.root.empty, {});

    const multi = X.xmlParse("<a/><b/>", { multiple: true });
    a.eq(multi.length, 2);
    a.eq(multi[0].name, "a");
    a.eq(multi[1].name, "b");

    const kept = X.xmlParse("<r>&unknown;</r>", { entities: "keep" });
    a.eq(kept.children[0], "&unknown;");
    a.throws(() => X.xmlParse("<r>&unknown;</r>", { entities: "strict" }), Error);
    a.throws(() => X.xmlParse("<a><b></a>"), Error);
    a.throws(() => X.xmlStringify(tree, { bogus: 1 }), TypeError);
    tr.hitN("roundtrip", 10, "xmlTree");

    const iters = sanScale(180, 65);
    for (let i = 0; i < iters; i++) {
        const txt = rng.ascii(rng.range(1, 16)).replace(/[\x00-\x08\x0b\x0c\x0e-\x1f]/g, "x");
        const val = rng.ascii(rng.range(0, 10)).replace(/[\x00-\x1f]/g, "y");
        const node = { name: "n" + (i % 10), attrs: { a: val }, children: [txt] };
        const ser = X.xmlStringify(node);
        const rep = X.xmlParse(ser, { trim: false });
        a.eq(rep.name, node.name);
        a.eq(rep.attrs.a, val);
        a.eq(rep.children[0], txt);
        tr.hit("random", "xmlParse/Stringify");
    }
});

t.test("XmlWriter streaming output and error checks", (a) => {
    const rng = makeRng(2202);
    const w = new X.XmlWriter({ indent: 2 });
    w.open("root", { v: "1&2" });
    w.open("child");
    w.text("a < b & c > d");
    a.ok(w.toString().includes("<root"));
    w.close();
    const fin1 = w.finish();
    const fin2 = w.finish();
    a.eq(fin1, fin2, "finish() is idempotent");
    const parsed = X.xmlParse(fin1, { trim: true });
    a.eq(parsed.name, "root");
    a.eq(parsed.attrs.v, "1&2");
    a.eq(parsed.children[0].children[0], "a < b & c > d");
    a.throws(() => w.close(), Error);
    a.throws(() => new X.XmlWriter().open("1bad"), Error);
    tr.hitN("roundtrip", 6, "XmlWriter");

    for (let i = 0; i < sanScale(160, 55); i++) {
        const wr = new X.XmlWriter();
        wr.open("doc", { n: String(i) });
        const body = rng.ascii(rng.range(1, 20)).replace(/[\x00-\x1f]/g, " ");
        wr.open("p");
        wr.text(body);
        const out = wr.finish();
        const p = X.xmlParse(out, { trim: false });
        a.eq(p.attrs.n, String(i));
        a.eq(p.children[0].children[0], body);
        tr.hit("random", "XmlWriter.roundtrip");
    }
});

t.test("SAXParser push mode, pull mode, and SAXParser.iterate across chunk sizes", async (a) => {
    const doc = '<?pi data?><!--c1--><root k="v"><b/>hello<![CDATA[raw <tag>]]></root>';
    const bytes = new TextEncoder().encode(doc);

    for (const cs of [1, 2, 3, 7, 16, 100]) {
        const pushEvents = [];
        const push = new X.SAXParser({
            onOpen(name, attrs) { pushEvents.push(["open", name, attrs]); },
            onClose(name) { pushEvents.push(["close", name]); },
            onText(text) { pushEvents.push(["text", text]); },
            onCData(text) { pushEvents.push(["cdata", text]); },
            onComment(text) { pushEvents.push(["comment", text]); },
            onPI(target, data) { pushEvents.push(["pi", target, data]); },
        });
        for (let p = 0; p < bytes.length; p += cs) {
            push.write(bytes.subarray(p, Math.min(bytes.length, p + cs)));
        }
        push.end();
        a.ok(pushEvents.some((e) => e[0] === "open" && e[1] === "root" && e[2].k === "v"));
        a.ok(pushEvents.some((e) => e[0] === "open" && e[1] === "b"));
        a.ok(pushEvents.some((e) => e[0] === "close" && e[1] === "b"));
        a.ok(pushEvents.some((e) => e[0] === "cdata" && e[1] === "raw <tag>"));
        a.ok(pushEvents.some((e) => e[0] === "comment" && e[1] === "c1"));
        a.ok(pushEvents.some((e) => e[0] === "pi" && e[1] === "pi"));

        const pull = new X.SAXParser();
        const pullEvents = [];
        for (let p = 0; p < bytes.length; p += cs) {
            pull.write(bytes.subarray(p, Math.min(bytes.length, p + cs)));
            let ev;
            while ((ev = pull.next()) !== null) pullEvents.push(ev);
        }
        pull.end();
        let ev;
        while ((ev = pull.next()) !== null) pullEvents.push(ev);
        a.ok(pullEvents.some((e) => e.event === "open" && e.name === "root"));
        a.ok(pullEvents.some((e) => e.event === "cdata" && e.text === "raw <tag>"));
        a.ok(pullEvents.every((e) => typeof e.offset === "number" && e.offset >= 0));
        tr.hitN("roundtrip", 12, "SAXParser.push/pull");
    }

    const chunks = [];
    for (let p = 0; p < bytes.length; p += 5) chunks.push(bytes.subarray(p, Math.min(bytes.length, p + 5)));
    const iterEvents = [];
    for await (const ev of X.SAXParser.iterate(chunks)) iterEvents.push(ev);
    a.ok(iterEvents.some((e) => e.event === "open" && e.name === "root"));
    a.ok(iterEvents.some((e) => e.event === "close" && e.name === "root"));

    async function* asyncGen() {
        for (const c of chunks) yield c;
    }
    const asyncEvents = [];
    for await (const ev of X.SAXParser.iterate(asyncGen())) asyncEvents.push(ev);
    a.eq(asyncEvents.length, iterEvents.length);
    tr.hitN("roundtrip", 4, "SAXParser.iterate");

    const rng = makeRng(2203);
    for (let i = 0; i < sanScale(160, 60); i++) {
        const tag = "t" + rng.int(100);
        const s = `<${tag} x="${i}">v${i}</${tag}>`;
        const p = new X.SAXParser();
        p.write(s);
        p.end();
        const evs = [];
        let e;
        while ((e = p.next()) !== null) evs.push(e);
        a.eq(evs.length, 3);
        a.eq(evs[0].name, tag);
        a.eq(evs[1].text, `v${i}`);
        a.eq(evs[2].name, tag);
        tr.hit("random", "SAXParser.pull");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
