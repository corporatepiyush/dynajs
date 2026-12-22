// covers: contract dyna:html.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as H from "dyna:html";

const t = suite("html-parametric");
const tr = createTracker("html");

t.test("htmlParse, htmlStringify, htmlText, Selector (all, first, matches), rewriteLinks", (a) => {
    const rng = makeRng(1701);
    const doc = H.htmlParse('<div id="main" class="box"><p class="lead">Hello <b>world</b>!</p><a href="/a" data-x="1">Link</a><img src="pic.png" srcset="a.png 1x, b.png 2x"></div>');
    a.ok(Array.isArray(doc) && doc.length >= 1);
    const root = doc[0];
    a.eq(root.name, "div");
    a.eq(root.attrs.id, "main");
    a.eq(H.htmlText(doc).trim(), "Hello world!Link");
    const ser = H.htmlStringify(root);
    a.ok(ser.includes("<div") && ser.includes("<b>world</b>"));
    a.eq(H.htmlText(H.htmlParse(ser)), H.htmlText(doc));
    tr.hitN("roundtrip", 4, "htmlParse/Stringify/Text");

    const selP = new H.Selector("div#main > p.lead");
    const pFirst = selP.first(doc);
    a.ok(pFirst && pFirst.name === "p");
    a.eq(selP.all(doc).length, 1);
    const selSimple = new H.Selector("p.lead");
    a.eq(selSimple.matches(pFirst), true);
    a.eq(selSimple.matches(root), false);
    const selMiss = new H.Selector("span.missing");
    a.eq(selMiss.first(doc), undefined);
    a.deep(selMiss.all(doc), []);
    a.throws(() => new H.Selector("div > >"), Error);
    tr.hitN("edge", 6, "Selector");

    const seen = [];
    const replaced = H.rewriteLinks(doc, (url, tag, attr) => {
        seen.push([tag, attr, url]);
        if (attr === "href") return "https://cdn.test" + url;
        if (attr === "src") return null;
        return "https://img.test/" + url;
    });
    a.ok(replaced >= 2);
    a.ok(seen.some(([tag, attr, url]) => tag === "a" && attr === "href" && url === "/a"));
    const aEl = new H.Selector("a").first(doc);
    a.eq(aEl.attrs.href, "https://cdn.test/a");
    const imgEl = new H.Selector("img").first(doc);
    a.eq(imgEl.attrs.src, "pic.png");
    tr.hitN("edge", 4, "rewriteLinks");

    const iters = sanScale(140, 50);
    for (let i = 0; i < iters; i++) {
        const tag = rng.pick(["div", "span", "p", "section", "article"]);
        const cls = "c" + rng.int(50);
        const txt = rng.ascii(rng.range(1, 20)).replace(/[<>&"]/g, "x");
        const html = `<${tag} class="${cls}">${txt}</${tag}>`;
        const parsed = H.htmlParse(html);
        a.eq(parsed[0].name, tag);
        a.eq(H.htmlText(parsed), txt);
        a.eq(new H.Selector(`${tag}.${cls}`).matches(parsed[0]), true);
        const reSer = H.htmlStringify(parsed[0]);
        a.eq(H.htmlText(H.htmlParse(reSer)), txt);
        tr.hitN("random", 2, "html.roundtrip");
    }
});

t.test("markdownToHTML: CommonMark, GFM tables, strikethrough, task lists, headingIds, autolinks, allowRawHTML", (a) => {
    const md = [
        "# Title One",
        "## Title One",
        "Some ~~strike~~ and **bold** and *italic*.",
        "- [x] done",
        "- [ ] todo",
        "",
        "| A | B |",
        "|---|---|",
        "| 1 | 2 |",
        "",
        "Visit https://example.com and <script>alert(1)</script>",
        "[bad](javascript:alert(1)) [ok](https://ok.test)",
    ].join("\n");

    const safe = H.markdownToHTML(md, { headingIds: true, autolinks: true, allowRawHTML: false });
    a.ok(safe.includes('id="title-one"'));
    a.ok(safe.includes('id="title-one-1"'));
    a.ok(safe.includes("<del>strike</del>"));
    a.ok(safe.includes("<table>"));
    a.ok(safe.includes('type="checkbox"'));
    a.ok(safe.includes('href="https://example.com"'));
    a.ok(!safe.includes("<script>"));
    a.ok(!safe.includes("javascript:"));
    a.ok(safe.includes('href="https://ok.test"'));

    const rawOk = H.markdownToHTML("<span>hi</span>", { allowRawHTML: true });
    a.ok(rawOk.includes("<span>hi</span>"));
    const rawEsc = H.markdownToHTML("<span>hi</span>", { allowRawHTML: false });
    a.ok(!rawEsc.includes("<span>"));
    a.throws(() => H.markdownToHTML("hi", { bogus: 1 }), TypeError);
    tr.hitN("edge", 12, "markdownToHTML");

    const rng = makeRng(1702);
    for (let i = 0; i < sanScale(80, 30); i++) {
        const w = rng.ascii(rng.range(1, 15)).replace(/[^A-Za-z0-9]/g, "a");
        const out = H.markdownToHTML(`# ${w}\n\n**${w}** ~~${w}~~`, { headingIds: true });
        a.ok(out.includes(`<strong>${w}</strong>`));
        a.ok(out.includes(`<del>${w}</del>`));
        tr.hit("random", "markdownToHTML");
    }
});

t.test("Sanitizer allow-list, protocols, XSS stripping, and Template engine", (a) => {
    const san = new H.Sanitizer({
        allow: { a: ["href", "title"], p: true, b: [], em: [] },
        protocols: { "a.href": ["https", "mailto"] },
    });
    const clean1 = san.clean('<p onclick="evil()">Hello <b>world</b><script>bad()</script><a href="https://ok.test" title="t">ok</a><a href="javascript:alert(1)">no</a></p>');
    a.ok(!clean1.includes("<script"));
    a.ok(!clean1.includes("onclick"));
    a.ok(!clean1.includes("javascript:"));
    a.ok(clean1.includes('href="https://ok.test"'));
    a.ok(clean1.includes("<b>world</b>"));
    a.throws(() => new H.Sanitizer(), TypeError);
    a.throws(() => new H.Sanitizer({ allow: null }), TypeError);
    tr.hitN("edge", 7, "Sanitizer");

    const rng = makeRng(1703);
    const attacks = [
        '<img src=x onerror=alert(1)>',
        '<a href="javascript:void(0)">x</a>',
        '<a href="data:text/html,<script>1</script>">x</a>',
        '<svg onload=alert(1)>',
        '<iframe src="https://evil.test"></iframe>',
    ];
    for (let i = 0; i < sanScale(60, 25); i++) {
        const atk = rng.pick(attacks);
        const out = san.clean(`<p>${atk}<b>safe${i}</b></p>`);
        a.ok(!out.includes("alert(") && !out.includes("<script") && !out.includes("<iframe") && !out.includes("onerror"));
        a.ok(out.includes(`<b>safe${i}</b>`));
        tr.hit("random", "Sanitizer.clean");
    }

    const tmpl = new H.Template("<h1>{{title}}</h1>{{#items}}<li>{{name}}</li>{{/items}}{{^empty}}has{{/empty}}");
    const r1 = tmpl.render({ title: "<A&B>", items: [{ name: "x" }, { name: "y" }], empty: false });
    a.ok(r1.includes("&lt;A&amp;B&gt;"));
    a.ok(r1.includes("<li>x</li><li>y</li>"));
    a.ok(r1.includes("has"));

    const tmplRaw = new H.Template("{{html}}", { escape: false });
    a.eq(tmplRaw.render({ html: "<b>ok</b>" }), "<b>ok</b>");

    for (let i = 0; i < sanScale(80, 30); i++) {
        const v = rng.ascii(rng.range(1, 16));
        const out = new H.Template("{{v}}").render({ v });
        a.eq(H.htmlText(H.htmlParse(`<span>${out}</span>`)), v);
        tr.hit("random", "Template.render");
    }
    tr.hitN("edge", 4, "Template");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
