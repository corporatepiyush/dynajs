// covers: contract dyna:xml.* -- function-level spec for XML DOM, SAX, writer, namespaces, entities, and serialization
import { describeModule, verify } from "dyna:test";
import { xmlParse, xmlStringify, xmlToObject, XmlWriter, SAXParser } from "dyna:xml";

const m = describeModule("dyna:xml");

const xmlNamePool = ["item", "ns:node", "entry", "meta", "x_1", "data-v2", "section"];
const xmlTextPool = [
    "hello",
    "a & b < c > d",
    "quotes \"double\" and 'single'",
    "café 日本語",
    "1 + 2 = 3",
    "line1\nline2",
];

const xmlTreeGen = {
    generate(rng, depth = 0) {
        const name = depth === 0 ? "root" : rng.pick(xmlNamePool);
        const attrs = {};
        const attrCount = rng.int(0, 3);
        for (let i = 0; i < attrCount; i++) {
            const k = i === 0 && depth === 0 && rng.bool(0.5) ? "xmlns:ns" : "a" + i;
            attrs[k] = i === 0 && k === "xmlns:ns" ? "http://example.com/ns" : rng.pick(xmlTextPool);
        }
        const children = [];
        const childCount = rng.int(0, depth >= 2 ? 1 : 3);
        let prevText = false;
        for (let i = 0; i < childCount; i++) {
            const makeText = depth >= 2 || rng.bool(0.4);
            if (makeText && !prevText) {
                children.push(rng.pick(xmlTextPool));
                prevText = true;
            } else {
                children.push(this.generate(rng, depth + 1));
                prevText = false;
            }
        }
        return { name, attrs, children };
    },
    shrink(node) {
        if (!node || !Array.isArray(node.children) || node.children.length === 0) return [];
        return [{ name: node.name, attrs: node.attrs, children: [] }];
    },
};

function domFromSaxEvents(events) {
    const stack = [];
    let root = null;
    for (const ev of events) {
        if (ev.event === "open") {
            const node = { name: ev.name, attrs: Object.assign({}, ev.attrs), children: [] };
            if (stack.length > 0) stack[stack.length - 1].children.push(node);
            else root = node;
            stack.push(node);
        } else if (ev.event === "text" || ev.event === "cdata") {
            if (stack.length > 0 && ev.text.length > 0) {
                const kids = stack[stack.length - 1].children;
                if (kids.length > 0 && typeof kids[kids.length - 1] === "string") {
                    kids[kids.length - 1] += ev.text;
                } else {
                    kids.push(ev.text);
                }
            }
        } else if (ev.event === "close") {
            stack.pop();
        }
    }
    return root;
}

function pullAllEvents(doc, chunkSize = 0) {
    const p = new SAXParser();
    const out = [];
    if (chunkSize > 0) {
        const bytes = new TextEncoder().encode(doc);
        for (let i = 0; i < bytes.length; i += chunkSize) {
            p.write(bytes.subarray(i, i + chunkSize));
            let ev;
            while ((ev = p.next()) !== null) out.push(ev);
        }
    } else {
        p.write(doc);
        let ev;
        while ((ev = p.next()) !== null) out.push(ev);
    }
    p.end();
    let ev;
    while ((ev = p.next()) !== null) out.push(ev);
    return out;
}

m.fn("xmlParse", (t) => {
    t.it("parses nested elements, attributes, namespaces, self-closing tags, entities, CDATA, comments, and PIs", (a) => {
        const doc = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>" +
            "<!-- leading comment -->" +
            "<ns:root xmlns:ns=\"http://example.com/ns\" id=\"42\" title='a &amp; &lt;b&gt; &quot;c&quot; &apos;d&apos;'>" +
            "  <ns:empty/>" +
            "  <text>hi &amp; &#65; &#x42;<![CDATA[ <raw> & untouched ]]></text>" +
            "  <!-- mid comment -->" +
            "  <?target pi-data?>" +
            "</ns:root>";
        const tree = xmlParse(doc, { trim: true });
        a.expect(tree.name).toBe("ns:root");
        a.expect(tree.attrs).toEqual({
            "xmlns:ns": "http://example.com/ns",
            id: "42",
            title: "a & <b> \"c\" 'd'",
        });
        a.expect(tree.children.length).toBe(2);
        a.expect(tree.children[0]).toEqual({ name: "ns:empty", attrs: {}, children: [] });
        a.expect(tree.children[1].name).toBe("text");
        a.expect(tree.children[1].children.join("")).toBe("hi & A B <raw> & untouched ");
    });

    t.it("supports trim, entities: strict vs keep, and multiple root elements", (a) => {
        const spaced = "<root>\n  <a/>  \n  hi  \n</root>";
        const kept = xmlParse(spaced, { trim: false });
        const trimmed = xmlParse(spaced, { trim: true });
        a.expect(kept.children.length).toBeGreaterThan(trimmed.children.length);

        const unknownEnt = "<root>&custom;</root>";
        a.expect(() => xmlParse(unknownEnt, { entities: "strict" })).toThrow();
        const keptEnt = xmlParse(unknownEnt, { entities: "keep" });
        a.expect(keptEnt.children).toEqual(["&custom;"]);

        const multi = "<a id=\"1\">one</a><b>two</b>";
        a.expect(() => xmlParse(multi)).toThrow();
        const roots = xmlParse(multi, { multiple: true });
        a.expect(Array.isArray(roots)).toBe(true);
        a.expect(roots.length).toBe(2);
        a.expect(roots[0]).toEqual({ name: "a", attrs: { id: "1" }, children: ["one"] });
        a.expect(roots[1]).toEqual({ name: "b", attrs: {}, children: ["two"] });
    });

    t.it("allows at most one DOCTYPE before root without expanding DTD/XXE entities", (a) => {
        const singleDtd = "<!DOCTYPE note><note>ok</note>";
        a.expect(xmlParse(singleDtd)).toEqual({ name: "note", attrs: {}, children: ["ok"] });

        const xxe = "<!DOCTYPE foo [<!ENTITY xxe SYSTEM \"file:///etc/passwd\">]><foo>&xxe;</foo>";
        a.expect(() => xmlParse(xxe)).toThrow();

        const internalEntity = "<!DOCTYPE foo [<!ENTITY lol \"lol\">]><foo>&lol;</foo>";
        a.expect(() => xmlParse(internalEntity)).toThrow();

        const doubleDtd = "<!DOCTYPE a><!DOCTYPE b><a/>";
        a.expect(() => xmlParse(doubleDtd)).toThrow();

        const lateDtd = "<a/><!DOCTYPE a>";
        a.expect(() => xmlParse(lateDtd)).toThrow();
    });

    t.it("rejects malformed XML, unclosed tags, depth bombs, and invalid option bags", (a) => {
        const deep = "<a>".repeat(260) + "</a>".repeat(260);
        verify.rejectsAll(a, (src) => xmlParse(src), [
            "",
            "   ",
            "<unclosed>",
            "<a></b>",
            "<a><b></a></b>",
            "<a x=\"1\" x=\"2\"/>",
            "<1bad/>",
            "<a><!-- unclosed</a>",
            "<a><!-- bad -- comment --></a>",
            "<a><![CDATA[unclosed</a>",
            "<a>bad ]]> text</a>",
            "<a>&unknown;</a>",
            "<a><b></b></a><extra/>",
            deep,
        ]);

        verify.rejectsAll(a, (opts) => xmlParse("<a/>", opts), [
            123,
            { bogus: true },
            { entities: "loose" },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => xmlParse(x));
        verify.hostileArgs(a, (x) => xmlParse("<a/>", x));
        verify.prototypeIntegrity(a, () => {
            const node = xmlParse("<__proto__ __proto__=\"safe\"><constructor>1</constructor></__proto__>");
            a.expect(Object.prototype.hasOwnProperty.call(node.attrs, "__proto__")).toBe(true);
        });
    });
});

m.fn("xmlStringify", (t) => {
    t.it("roundtrips generated XML DOM trees including namespaces and entity escaping", (a) => {
        verify.roundtrip(a, {
            encode: (node) => xmlStringify(node),
            decode: (xml) => xmlParse(xml, { trim: false }),
            gen: xmlTreeGen,
            trials: 60,
            seed: 20260701,
        });
    });

    t.it("supports indent 0..16 and rejects out-of-range indent, unknown options, and >256 depth", (a) => {
        const tree = {
            name: "root",
            attrs: { k: "a&b\"c<d>e" },
            children: [{ name: "child", attrs: {}, children: ["x & y < z"] }],
        };
        const pretty = xmlStringify(tree, { indent: 2 });
        a.expect(pretty).toContain("\n  <child>");
        a.expect(xmlParse(pretty, { trim: true })).toEqual(tree);

        const compact = xmlStringify(tree, { indent: 0 });
        a.expect(xmlParse(compact, { trim: false })).toEqual(tree);

        let deep = { name: "leaf", attrs: {}, children: [] };
        for (let i = 0; i < 260; i++) deep = { name: "n", attrs: {}, children: [deep] };
        a.expect(() => xmlStringify(deep)).toThrow();

        verify.rejectsAll(a, (opts) => xmlStringify(tree, opts), [
            { bogus: true },
            { indent: -1 },
            { indent: 17 },
        ]);
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => xmlStringify(x));
        verify.hostileArgs(a, (x) => xmlStringify({ name: "a", attrs: {}, children: [] }, x));
        verify.prototypeIntegrity(a, () => {
            xmlStringify({ name: "a", attrs: { x: "1" }, children: ["hi"] });
        });
    });
});

m.fn("xmlToObject", (t) => {
    t.it("collapses attributes to @name, mixed text to #text, repeated children to arrays, text-only to string, empty to {}", (a) => {
        const doc = "<catalog ver=\"2\">" +
            "<empty/>" +
            "<title>Books</title>" +
            "<item id=\"1\">Alpha</item>" +
            "<item id=\"2\">Beta</item>" +
            "<mixed>lead<sub/>tail</mixed>" +
            "</catalog>";
        const obj = xmlToObject(xmlParse(doc, { trim: true }));
        a.expect(obj).toEqual({
            catalog: {
                "@ver": "2",
                empty: {},
                title: "Books",
                item: [
                    { "@id": "1", "#text": "Alpha" },
                    { "@id": "2", "#text": "Beta" },
                ],
                mixed: {
                    "#text": "leadtail",
                    sub: {},
                },
            },
        });
    });

    t.it("handles hostile arguments and preserves prototype integrity", (a) => {
        verify.hostileArgs(a, (x) => xmlToObject(x));
        verify.prototypeIntegrity(a, () => {
            xmlToObject(xmlParse("<a x=\"1\">hi</a>"));
        });
    });
});

m.cls("XmlWriter", (c) => {
    c.fn("open", (t) => {
        t.it("writes opening tags with escaped attributes and rejects invalid element names", (a) => {
            const w = new XmlWriter();
            w.open("ns:doc", { id: "1", expr: "a < b & \"c\"" });
            a.expect(w.toString()).toContain("<ns:doc");
            a.expect(w.toString()).toContain("&lt;");
            a.expect(w.toString()).toContain("&amp;");
            a.expect(w.toString()).toContain("&quot;");
            a.expect(xmlParse(w.finish())).toEqual({
                name: "ns:doc",
                attrs: { id: "1", expr: "a < b & \"c\"" },
                children: [],
            });

            verify.rejectsAll(a, (badName) => {
                const w2 = new XmlWriter();
                w2.open(badName);
            }, ["", "123", "<bad>", "a b", "bad/name"]);
        });
    });

    c.fn("text", (t) => {
        t.it("escapes &, <, and > in text nodes", (a) => {
            const w = new XmlWriter();
            w.open("p");
            w.text("1 < 2 & 3 > 0");
            const xml = w.finish();
            a.expect(xml).toBe("<p>1 &lt; 2 &amp; 3 &gt; 0</p>");
            a.expect(xmlParse(xml)).toEqual({ name: "p", attrs: {}, children: ["1 < 2 & 3 > 0"] });
        });
    });

    c.fn("close", (t) => {
        t.it("closes innermost open element and throws when no element is open", (a) => {
            const w = new XmlWriter();
            a.expect(() => w.close()).toThrow();
            w.open("a");
            w.open("b");
            w.close();
            a.expect(w.toString()).toBe("<a><b></b>");
            w.close();
            a.expect(w.toString()).toBe("<a><b></b></a>");
            a.expect(() => w.close()).toThrow();
        });
    });

    c.fn("toString", (t) => {
        t.it("returns bytes written so far without closing open elements", (a) => {
            const w = new XmlWriter();
            w.open("root");
            w.open("child");
            w.text("hi");
            const partial = w.toString();
            a.expect(partial).toBe("<root><child>hi");
            w.text("!");
            a.expect(w.finish()).toBe("<root><child>hi!</child></root>");
        });
    });

    c.fn("finish", (t) => {
        t.it("closes all open elements, is idempotent, supports indent, and handles deep nesting (>256)", (a) => {
            const w = new XmlWriter({ indent: 2 });
            w.open("root");
            w.open("a");
            w.text("v");
            const first = w.finish();
            const second = w.finish();
            a.expect(first).toBe(second);
            a.expect(xmlParse(first, { trim: true })).toEqual({
                name: "root",
                attrs: {},
                children: [{ name: "a", attrs: {}, children: ["v"] }],
            });

            const deep = new XmlWriter();
            const depth = 400;
            for (let i = 0; i < depth; i++) deep.open("n");
            deep.text("core");
            const out = deep.finish();
            a.expect(out.startsWith("<n>".repeat(10))).toBe(true);
            a.expect(out.endsWith("</n>".repeat(10))).toBe(true);

            verify.rejectsAll(a, (opts) => new XmlWriter(opts), [
                123,
                { bogus: true },
                { indent: -1 },
                { indent: 17 },
            ]);
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new XmlWriter(x));
            verify.prototypeIntegrity(a, () => {
                const w = new XmlWriter();
                w.open("a");
                w.text("ok");
                w.finish();
            });
        });
    });
});

m.cls("SAXParser", (c) => {
    c.fn("write", (t) => {
        t.it("streams push events matching pull events across string and byte-chunked inputs", (a) => {
            const doc = "<?xml version=\"1.0\"?><!-- top --><feed id=\"9\">" +
                "<meta name=\"t\">v &amp; w</meta><empty/>" +
                "<![CDATA[1 < 2]]><?pi data?></feed>";

            const pushed = [];
            const pushParser = new SAXParser({
                onOpen: (name, attrs) => pushed.push({ event: "open", name, attrs }),
                onClose: (name) => pushed.push({ event: "close", name }),
                onText: (text) => pushed.push({ event: "text", text }),
                onCData: (text) => pushed.push({ event: "cdata", text }),
                onComment: (text) => pushed.push({ event: "comment", text }),
                onPI: (name, text) => pushed.push({ event: "pi", name, text }),
            });
            const bytes = new TextEncoder().encode(doc);
            for (let i = 0; i < bytes.length; i += 5) {
                pushParser.write(bytes.subarray(i, i + 5));
            }
            pushParser.end();

            const pulled = pullAllEvents(doc, 7).map((ev) => {
                const copy = { event: ev.event };
                if (ev.name !== undefined) copy.name = ev.name;
                if (ev.attrs !== undefined) copy.attrs = ev.attrs;
                if (ev.text !== undefined) copy.text = ev.text;
                return copy;
            });
            a.expect(pushed).toEqual(pulled);
        });

        t.it("differentially matches xmlParse DOM tree across generated documents", (a) => {
            verify.differential(a, {
                impl: (tree) => {
                    const xml = xmlStringify(tree);
                    return domFromSaxEvents(pullAllEvents(xml, 11));
                },
                oracle: (tree) => {
                    const xml = xmlStringify(tree);
                    return xmlParse(xml, { trim: false });
                },
                gen: xmlTreeGen,
                trials: 50,
                seed: 20260702,
            });
        });
    });

    c.fn("end", (t) => {
        t.it("runs end-of-document validation in push mode and throws on malformed/unclosed/trailing XML", (a) => {
            const badPush = new SAXParser({ onOpen: () => {} });
            a.expect(() => badPush.write("<a><b></a>")).toThrow();

            const unclosedPush = new SAXParser({ onOpen: () => {} });
            unclosedPush.write("<a>");
            a.expect(() => unclosedPush.end()).toThrow();

            const trailingPush = new SAXParser({ onOpen: () => {} });
            a.expect(() => {
                trailingPush.write("<a/><b/>");
                trailingPush.end();
            }).toThrow();
        });
    });

    c.fn("next", (t) => {
        t.it("yields SAXEvent objects with byte offsets, returns null when drained, and makes errors sticky", (a) => {
            const p = new SAXParser();
            a.expect(p.next()).toBeNull();
            p.write("<a x=\"1\">hi<b/></a>");
            const evs = [];
            let ev;
            while ((ev = p.next()) !== null) evs.push(ev);
            p.end();
            a.expect(p.next()).toBeNull();
            a.expect(evs.map((e) => e.event)).toEqual(["open", "text", "open", "close", "close"]);
            a.expect(evs[0].offset).toBe(0);
            a.expect(evs[1].text).toBe("hi");
            a.expect(evs[2].name).toBe("b");
            a.expect(evs[3].name).toBe("b");

            const bad = new SAXParser();
            bad.write("<a></b>");
            bad.end();
            a.expect(bad.next().event).toBe("open");
            a.expect(() => bad.next()).toThrow();
            a.expect(() => bad.next()).toThrow();
        });

        t.it("supports entities: keep vs strict in pull mode and rejects invalid constructor options", (a) => {
            const keep = new SAXParser(undefined, { entities: "keep" });
            keep.write("<a>&custom;</a>");
            keep.end();
            const evs = [];
            let ev;
            while ((ev = keep.next()) !== null) evs.push(ev);
            a.expect(evs[1]).toEqual({ event: "text", text: "&custom;", offset: 3 });

            verify.rejectsAll(a, (opts) => new SAXParser(undefined, opts), [
                { entities: "invalid" },
            ], RangeError);
        });
    });

    c.fn("iterate", (t) => {
        t.it("async-iterates SAXEvent objects over sync and async iterables of string and byte chunks", async (a) => {
            const enc = new TextEncoder();
            const chunks = ["<root><a ", "id=\"1\">hi", " &amp; bye</a>", "<b/></root>"];
            const syncEvs = [];
            for await (const ev of SAXParser.iterate(chunks)) syncEvs.push(ev);
            a.expect(domFromSaxEvents(syncEvs)).toEqual(xmlParse(chunks.join(""), { trim: false }));

            async function* asyncBytes() {
                for (const c of chunks) yield enc.encode(c);
            }
            const asyncEvs = [];
            for await (const ev of SAXParser.iterate(asyncBytes(), { entities: "strict" })) {
                asyncEvs.push(ev);
            }
            a.expect(asyncEvs.map((e) => e.event)).toEqual(syncEvs.map((e) => e.event));
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => {
                const p = new SAXParser();
                p.write(x);
            });
            verify.prototypeIntegrity(a, () => {
                pullAllEvents("<a x=\"1\"><b/></a>");
            });
        });
    });
});

m.run();
