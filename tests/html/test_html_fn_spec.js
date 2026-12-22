// covers: contract dyna:html.* -- function-level spec for HTML DOM, CSS selectors, sanitizer, and entities
import { describeModule, gen, verify } from "dyna:test";
import {
    htmlParse,
    htmlStringify,
    htmlText,
    markdownToHTML,
    Selector,
    Sanitizer,
    rewriteLinks,
    Template,
} from "dyna:html";

const m = describeModule("dyna:html");

const safeTextGen = gen.map(
    gen.array(
        gen.oneOf(["a", "b", "Z", "0", " ", "&", "<", ">", "\"", "'", "é", "日"]),
        { min: 0, max: 24 }
    ),
    (chars) => chars.join("")
);

const safeAttrValGen = gen.map(
    gen.array(
        gen.oneOf(["a", "b", "1", "-", "_", "/", ":", "&", "<", ">", "\"", "'"]),
        { min: 0, max: 20 }
    ),
    (chars) => chars.join("")
);

const safeNodeGen = gen.map(
    gen.record({
        tag: gen.oneOf(["div", "span", "p", "section", "a"]),
        id: safeAttrValGen,
        text: safeTextGen,
        childText: safeTextGen,
    }),
    ({ tag, id, text, childText }) => ({
        name: tag,
        attrs: id.length > 0 ? { id } : {},
        children: [
            ...(text.length > 0 ? [text] : []),
            {
                name: "em",
                attrs: {},
                children: childText.length > 0 ? [childText] : [],
            },
        ],
    })
);

m.fn("htmlParse", (t) => {
    t.it("parses elements, attributes, void tags, entities, and raw text elements", (a) => {
        const doc = htmlParse(
            "<!doctype html><!-- ignored --><div id=\"main\" class='box active' data-x=42 disabled>" +
            "<span>Tom &amp; Jerry &lt;3&gt; &quot;hi&quot; &#39;ok&#39; &#x41;</span>" +
            "<br><img src=\"a.png\"><script>if (a < b && c > d) {}</script></div>"
        );
        a.expect(doc).toHaveLength(1);
        const div = doc[0];
        a.expect(div.name).toBe("div");
        a.expect(div.attrs).toEqual({
            id: "main",
            class: "box active",
            "data-x": "42",
            disabled: "",
        });
        a.expect(div.children).toHaveLength(4);
        a.expect(div.children[0].name).toBe("span");
        a.expect(div.children[0].children).toEqual(["Tom & Jerry <3> \"hi\" 'ok' A"]);
        a.expect(div.children[1]).toEqual({ name: "br", attrs: {}, children: [] });
        a.expect(div.children[2]).toEqual({ name: "img", attrs: { src: "a.png" }, children: [] });
        a.expect(div.children[3].name).toBe("script");
        a.expect(div.children[3].children).toEqual(["if (a < b && c > d) {}"]);
    });

    t.it("handles empty input, multiple roots, Unicode, and case normalization", (a) => {
        a.expect(htmlParse("")).toEqual([]);
        a.expect(htmlParse("   ")).toEqual(["   "]);
        const roots = htmlParse("<DIV DATA-K=\"v\">日本語</DIV><P>🚀</P>");
        a.expect(roots).toHaveLength(2);
        a.expect(roots[0].name).toBe("div");
        a.expect(roots[0].attrs["data-k"]).toBe("v");
        a.expect(roots[0].children).toEqual(["日本語"]);
        a.expect(roots[1].name).toBe("p");
        a.expect(roots[1].children).toEqual(["🚀"]);
    });

    t.it("rejects excessive nesting depth and non-string inputs", (a) => {
        const deep = "<div>".repeat(260) + "x" + "</div>".repeat(260);
        verify.rejectsAll(a, (x) => htmlParse(x), [deep], RangeError);
        verify.hostileArgs(a, (x) => htmlParse(x));
        verify.prototypeIntegrity(a, () => {
            htmlParse("<p class=\"a\">hello &amp; world</p>");
        });
    });
});

m.fn("htmlStringify", (t) => {
    t.it("serializes elements, void tags, and escapes text and attribute values", (a) => {
        const node = {
            name: "div",
            attrs: { id: "a\"b&c<d>", title: "x" },
            children: [
                "1 < 2 & 3 > 0",
                { name: "br", attrs: {}, children: [] },
                { name: "img", attrs: { src: "pic.png", alt: "a\"b" }, children: [] },
            ],
        };
        const out = htmlStringify(node);
        a.expect(out).toStartWith("<div ");
        a.expect(out).toContain("id=\"a&quot;b&amp;c&lt;d&gt;\"");
        a.expect(out).toContain("1 &lt; 2 &amp; 3 &gt; 0");
        a.expect(out).toContain("<br>");
        a.expect(out).toContain("<img ");
        a.expect(out).toEndWith("</div>");
    });

    t.it("roundtrips safe DOM trees through htmlStringify and htmlParse", (a) => {
        verify.roundtrip(a, {
            encode: (node) => htmlStringify(node),
            decode: (str) => htmlParse(str)[0],
            gen: safeNodeGen,
            trials: 60,
            seed: 101,
        });
    });

    t.it("rejects malformed node shapes, cyclic trees, and hostile arguments", (a) => {
        const cyclic = { name: "div", attrs: {}, children: [] };
        cyclic.children.push(cyclic);
        a.expect(htmlStringify(null)).toBe("");
        a.expect(htmlStringify(undefined)).toBe("");
        a.expect(htmlStringify("a<b&c")).toBe("a&lt;b&amp;c");
        verify.rejectsAll(a, (x) => htmlStringify(x), [
            {},
            { name: "" },
            { name: "bad tag", attrs: {}, children: [] },
            cyclic,
        ]);
        verify.hostileArgs(a, (x) => htmlStringify(x));
        verify.prototypeIntegrity(a, () => {
            htmlStringify({ name: "span", attrs: { class: "k" }, children: ["hi"] });
        });
    });
});

m.fn("htmlText", (t) => {
    t.it("extracts visible text from single nodes and node arrays", (a) => {
        const doc = htmlParse("<div>Hello <b>world</b><span>! &amp; more</span></div><p>Next</p>");
        a.expect(htmlText(doc[0])).toBe("Hello world! & more");
        a.expect(htmlText(doc)).toBe("Hello world! & moreNext");
        a.expect(htmlText([])).toBe("");
        a.expect(htmlText({ name: "div", attrs: {}, children: [] })).toBe("");
    });

    t.it("handles primitive inputs, hostile arguments, and preserves prototype integrity", (a) => {
        a.expect(htmlText(null)).toBe("");
        a.expect(htmlText(undefined)).toBe("");
        a.expect(htmlText(123)).toBe("");
        a.expect(htmlText("plain")).toBe("plain");
        verify.hostileArgs(a, (x) => htmlText(x));
        verify.prototypeIntegrity(a, () => {
            htmlText(htmlParse("<p>abc</p>"));
        });
    });
});

m.fn("markdownToHTML", (t) => {
    t.it("renders CommonMark blocks, inline formatting, links, and entities", (a) => {
        const md = [
            "# Title",
            "",
            "Hello *em* **strong** `code` &amp; &#65;.",
            "",
            "- one",
            "- two",
            "",
            "> quoted",
            "",
            "```js",
            "const x = 1 < 2;",
            "```",
            "",
            "[ok](https://example.com) and ![alt](https://example.com/i.png)",
        ].join("\n");
        const out = markdownToHTML(md);
        a.expect(out).toContain("<h1>Title</h1>");
        a.expect(out).toContain("<em>em</em>");
        a.expect(out).toContain("<strong>strong</strong>");
        a.expect(out).toContain("<code>code</code>");
        a.expect(out).toContain("&amp; A");
        a.expect(out).toContain("<ul>");
        a.expect(out).toContain("<blockquote>");
        a.expect(out).toContain("const x = 1 &lt; 2;");
        a.expect(out).toContain("<a href=\"https://example.com\">ok</a>");
        a.expect(out).toContain("<img src=\"https://example.com/i.png\" alt=\"alt\"");
    });

    t.it("supports GFM tables, strikethrough, and task lists", (a) => {
        const md = [
            "~~gone~~",
            "",
            "- [x] done",
            "- [ ] todo",
            "",
            "| A | B |",
            "| --- | ---: |",
            "| 1 | 2 |",
        ].join("\n");
        const out = markdownToHTML(md);
        a.expect(out).toContain("<del>gone</del>");
        a.expect(out).toContain("checked");
        a.expect(out).toContain("<table>");
        a.expect(out).toContain("<th>A</th>");
        a.expect(out).toContain("<td");
    });

    t.it("sanitizes disallowed URL schemes and enforces allowRawHTML default false", (a) => {
        const unsafe = "[click](javascript:alert(1)) [d](data:text/html,x) <script>evil()</script>";
        const safeOut = markdownToHTML(unsafe);
        a.expect(safeOut).not.toContain("javascript:");
        a.expect(safeOut).not.toContain("data:text/html");
        a.expect(safeOut).not.toContain("<script>");
        a.expect(safeOut).toContain("&lt;script&gt;");

        const rawOut = markdownToHTML("<div class=\"ok\">hi</div>", { allowRawHTML: true });
        a.expect(rawOut).toContain("<div class=\"ok\">hi</div>");
    });

    t.it("supports headingIds with github-slugger deduplication and autolinks option", (a) => {
        const md = "# Hello World!\n\n## Hello World!\n\n### 日本語 Test\n\n#### !!!\n";
        const withIds = markdownToHTML(md, { headingIds: true });
        a.expect(withIds).toContain("id=\"hello-world\"");
        a.expect(withIds).toContain("id=\"hello-world-1\"");
        a.expect(withIds).toContain("id=\"日本語-test\"");
        a.expect(withIds).toContain("<h4>!!!</h4>");

        const bare = "Visit https://example.com or www.example.org or test@example.com";
        const noAuto = markdownToHTML(bare);
        a.expect(noAuto).not.toContain("<a href=");
        const withAuto = markdownToHTML(bare, { autolinks: true });
        a.expect(withAuto).toContain("href=\"https://example.com\"");
        a.expect(withAuto).toContain("href=\"http://www.example.org\"");
        a.expect(withAuto).toContain("href=\"mailto:test@example.com\"");
    });

    t.it("treats nesting past 100 as text and rejects unknown options and hostile args", (a) => {
        const deepQuote = "> ".repeat(110) + "leaf";
        const out = markdownToHTML(deepQuote);
        a.expect(out).toContain("leaf");

        verify.rejectsAll(a, (opts) => markdownToHTML("hi", opts), [
            { unknownKey: true },
            { allowRawHTML: "yes" },
            { headingIds: 1 },
            { autolinks: "true" },
            "bad-opts",
        ], TypeError);
        verify.hostileArgs(a, (x) => markdownToHTML(x));
        verify.prototypeIntegrity(a, () => {
            markdownToHTML("# Heading", { headingIds: true, autolinks: true });
        });
    });
});

m.cls("Selector", (c) => {
    const sampleDoc = htmlParse(
        "<div id=\"root\" class=\"wrap main\" data-lang=\"en-US\" data-tags=\"a b c\">" +
        "<header><h1 class=\"title\">Top</h1></header>" +
        "<ul class=\"list\">" +
        "<li class=\"item first\" data-id=\"1\"><a href=\"https://a.test\">A</a></li>" +
        "<li class=\"item\" data-id=\"2\"><a href=\"http://b.test/path\">B</a></li>" +
        "<li class=\"item last\" data-id=\"3\"><span></span></li>" +
        "</ul>" +
        "</div>"
    );

    c.fn("constructor", (t) => {
        t.it("compiles valid CSS selectors and rejects malformed or unsupported selectors", (a) => {
            a.expect(new Selector("div#root.wrap.main")).toBeInstanceOf(Selector);
            a.expect(new Selector("ul > li.item")).toBeInstanceOf(Selector);
            a.expect(new Selector("h1, li[data-id=\"2\"]")).toBeInstanceOf(Selector);
            verify.rejectsAll(a, (s) => new Selector(s), [
                "",
                "   ",
                "div >",
                "> div",
                "div + span",
                "div ~ span",
                "div[data-lang|=\"en\"]",
                "span:empty",
                "div[attr=",
                "div..cls",
                "div,,span",
                123,
                null,
            ]);
            verify.hostileArgs(a, (x) => new Selector(x));
        });
    });

    c.fn("all", (t) => {
        t.param("selector query matrix", [
            { sel: "#root", count: 1 },
            { sel: ".item", count: 3 },
            { sel: "ul > li", count: 3 },
            { sel: "div a", count: 2 },
            { sel: "[data-tags~=\"b\"]", count: 1 },
            { sel: "a[href^=\"https://\"]", count: 1 },
            { sel: "a[href$=\"/path\"]", count: 1 },
            { sel: "a[href*=\"b.test\"]", count: 1 },
            { sel: "li:first-child", count: 1 },
            { sel: "li:last-child", count: 1 },
            { sel: "h1, a", count: 3 },
            { sel: "nonexistent", count: 0 },
        ], (a, row) => {
            const s = new Selector(row.sel);
            a.expect(s.all(sampleDoc)).toHaveLength(row.count);
            a.expect(s.all(sampleDoc[0])).toHaveLength(row.count);
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            const s = new Selector("li.item");
            verify.hostileArgs(a, (x) => s.all(x));
            verify.prototypeIntegrity(a, () => {
                s.all(sampleDoc);
            });
        });
    });

    c.fn("first", (t) => {
        t.it("returns the first matching element or undefined when none match", (a) => {
            const item = new Selector("li.item").first(sampleDoc);
            a.expect(item).toBeDefined();
            a.expect(item.attrs["data-id"]).toBe("1");
            a.expect(new Selector("li.item").first(sampleDoc[0]).attrs["data-id"]).toBe("1");
            a.expect(new Selector("article").first(sampleDoc)).toBeUndefined();
            verify.hostileArgs(a, (x) => new Selector("div").first(x));
        });
    });

    c.fn("matches", (t) => {
        t.it("tests single-node match and rejects selectors with combinators", (a) => {
            const root = sampleDoc[0];
            a.expect(new Selector("div#root.wrap").matches(root)).toBe(true);
            a.expect(new Selector("span").matches(root)).toBe(false);
            a.expect(() => new Selector("div span").matches(root)).toThrow(TypeError);
            a.expect(() => new Selector("ul > li").matches(root)).toThrow(TypeError);
            verify.hostileArgs(a, (x) => new Selector("div").matches(x));
        });
    });
});

m.cls("Sanitizer", (c) => {
    c.fn("constructor", (t) => {
        t.it("requires an explicit allow-list and rejects invalid options", (a) => {
            const s1 = new Sanitizer({ allow: { p: [], a: ["href"], b: true } });
            a.expect(s1).toBeInstanceOf(Sanitizer);
            const s2 = new Sanitizer({
                allow: { a: ["href"], img: ["src", "alt"] },
                protocols: { "a.href": ["https", "mailto"], "img.src": ["https"] },
            });
            a.expect(s2).toBeInstanceOf(Sanitizer);

            verify.rejectsAll(a, (opts) => new Sanitizer(opts), [
                undefined,
                null,
                {},
                { allow: null },
                { allow: "div" },
            ], TypeError);
            verify.hostileArgs(a, (x) => new Sanitizer(x));
        });
    });

    c.fn("clean", (t) => {
        t.it("strips scripts, event handlers, disallowed tags, and dangerous URI schemes", (a) => {
            const san = new Sanitizer({
                allow: {
                    p: [],
                    b: true,
                    a: ["href", "title"],
                    img: ["src", "alt"],
                },
                protocols: {
                    "a.href": ["https", "http", "mailto"],
                    "img.src": ["https"],
                },
            });

            const dirty = [
                "<p onclick=\"alert(1)\">Hello <b>world</b></p>",
                "<script>alert('xss')</script>",
                "<style>body{display:none}</style>",
                "<iframe src=\"https://evil.test\"></iframe>",
                "<a href=\"javascript:alert(1)\" title=\"t\">bad1</a>",
                "<a href=\"  JaVaScRiPt:alert(2)\">bad2</a>",
                "<a href=\"&#106;avascript:alert(3)\">bad3</a>",
                "<a href=\"vbscript:msgbox(1)\">bad4</a>",
                "<a href=\"data:text/html,<script>alert(4)</script>\">bad5</a>",
                "<a href=\"https://good.test/page\">good</a>",
                "<img src=\"http://insecure.test/x.png\" onerror=\"alert(5)\" alt=\"pic\">",
                "<img src=\"https://secure.test/y.png\" alt=\"ok\">",
            ].join("");

            const out = san.clean(dirty);
            a.expect(out).toContain("<p>Hello <b>world</b></p>");
            a.expect(out).not.toContain("<script");
            a.expect(out).not.toContain("<style");
            a.expect(out).not.toContain("<iframe");
            a.expect(out).not.toContain("onclick");
            a.expect(out).not.toContain("onerror");
            a.expect(out).not.toContain("javascript:");
            a.expect(out).not.toContain("JaVaScRiPt:");
            a.expect(out).not.toContain("vbscript:");
            a.expect(out).not.toContain("data:text/html");
            a.expect(out).not.toContain("http://insecure.test");
            a.expect(out).toContain("href=\"https://good.test/page\"");
            a.expect(out).toContain("src=\"https://secure.test/y.png\"");
        });

        t.it("is idempotent on arbitrary HTML-like strings", (a) => {
            const san = new Sanitizer({
                allow: { p: [], b: true, a: ["href"] },
                protocols: { "a.href": ["https"] },
            });
            const htmlGen = gen.oneOf([
                "<p>plain &amp; text</p>",
                "<a href=\"https://example.com\">link</a>",
                "<a href=\"javascript:evil()\">x</a><script>1</script>",
                "<b><p>nested &lt;tag&gt;</p></b>",
                "<div onclick=x><img src=x onerror=y></div>",
                "",
            ]);
            verify.idempotent(a, {
                fn: (s) => san.clean(s),
                gen: htmlGen,
                trials: 30,
                seed: 202,
            });
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            const san = new Sanitizer({ allow: { p: [] } });
            verify.hostileArgs(a, (x) => san.clean(x));
            verify.prototypeIntegrity(a, () => {
                san.clean("<p>ok</p><script>x</script>");
            });
        });
    });
});

m.fn("rewriteLinks", (t) => {
    t.it("rewrites href, src, and srcset in place and keeps original on null/undefined", (a) => {
        const doc = htmlParse(
            "<div>" +
            "<a href=\"/a\">A</a>" +
            "<a href=\"/keep\">K</a>" +
            "<img src=\"/img.png\" srcset=\"/s1.png 1x, /s2.png 2x\">" +
            "</div>"
        );
        const seen = [];
        const count = rewriteLinks(doc, (url, tag, attr) => {
            seen.push(`${tag}.${attr}:${url}`);
            if (url === "/keep") return null;
            if (url === "/s2.png") return undefined;
            return "https://cdn.test" + url;
        });
        a.expect(count).toBe(3);
        a.expect(seen).toContain("a.href:/a");
        a.expect(seen).toContain("a.href:/keep");
        a.expect(seen).toContain("img.src:/img.png");
        a.expect(seen).toContain("img.srcset:/s1.png");
        a.expect(seen).toContain("img.srcset:/s2.png");

        const out = htmlStringify(doc[0]);
        a.expect(out).toContain("href=\"https://cdn.test/a\"");
        a.expect(out).toContain("href=\"/keep\"");
        a.expect(out).toContain("src=\"https://cdn.test/img.png\"");
        a.expect(out).toContain("https://cdn.test/s1.png 1x");
        a.expect(out).toContain("/s2.png 2x");
    });

    t.it("works on single HTMLElement, propagates callback errors, and rejects bad args", (a) => {
        const node = htmlParse("<a href=\"/x\">X</a>")[0];
        a.expect(rewriteLinks(node, () => "/y")).toBe(1);
        a.expect(node.attrs.href).toBe("/y");

        a.expect(() => rewriteLinks(node, () => {
            throw new RangeError("boom");
        })).toThrow(RangeError);

        verify.rejectsAll(a, (fn) => rewriteLinks(node, fn), [null, undefined, 123, "fn"], TypeError);
        verify.hostileArgs(a, (x) => rewriteLinks(x, () => null));
        verify.prototypeIntegrity(a, () => {
            const d = htmlParse("<a href=\"/a\">a</a>");
            rewriteLinks(d, (u) => u + "!");
        });
    });
});

m.cls("Template", (c) => {
    c.fn("constructor", (t) => {
        t.it("compiles templates with default escape=true and opt-in escape=false", (a) => {
            const t1 = new Template("{{v}}");
            const t2 = new Template("{{v}}", { escape: false });
            a.expect(t1).toBeInstanceOf(Template);
            a.expect(t2).toBeInstanceOf(Template);
            a.expect(t1.render({ v: "<b>&\"'</b>" })).toBe("&lt;b&gt;&amp;&quot;&#39;&lt;/b&gt;");
            a.expect(t2.render({ v: "<b>hi</b>" })).toBe("<b>hi</b>");
        });

        t.it("rejects malformed syntax, excessive nesting, and hostile args", (a) => {
            const deepSection = "{{#a}}".repeat(65) + "x" + "{{/a}}".repeat(65);
            verify.rejectsAll(a, (src) => new Template(src), [
                "{{#open}}missing close",
                "{{/orphan}}",
                "{{#a}}{{/b}}",
                "{{unclosed",
                deepSection,
            ]);
            verify.hostileArgs(a, (x) => new Template(x));
        });
    });

    c.fn("render", (t) => {
        t.it("evaluates variables, dotted paths, raw triple-stache, sections, inverted sections, and comments", (a) => {
            const tpl = new Template(
                "{{! comment }}Hi {{user.name}} ({{{raw}}})! " +
                "{{#items}}[{{name}}:{{val}}]{{/items}}" +
                "{{^empty}}non-empty{{/empty}}" +
                "{{#flag}}YES{{/flag}}"
            );
            const out = tpl.render({
                user: { name: "A & B" },
                raw: "<em>ok</em>",
                items: [{ name: "x", val: 1 }, { name: "y", val: 2 }],
                empty: [],
                flag: true,
            });
            a.expect(out).toBe("Hi A &amp; B (<em>ok</em>)! [x:1][y:2]non-emptyYES");
            a.expect(new Template("{{missing}}").render()).toBe("");
            a.expect(new Template("{{missing}}").render({})).toBe("");
        });

        t.it("handles hostile data and preserves prototype integrity", (a) => {
            const tpl = new Template("Hello {{name}}!");
            verify.prototypeIntegrity(a, () => {
                tpl.render({ name: "world" });
            });
            a.expect(tpl.render(null)).toBe("Hello !");
            a.expect(tpl.render(undefined)).toBe("Hello !");
            a.expect(tpl.render(42)).toBe("Hello !");
        });
    });
});

m.run();
