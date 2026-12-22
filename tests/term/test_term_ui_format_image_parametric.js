// covers: contract dyna:term.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as TERM from "dyna:term";
import * as IMG from "dyna:image";

const t = suite("term-ui-format-image-parametric");
const tr = createTracker("term-ui-format-image");

t.after(() => {
    TERM.a11y.set(null);
});

t.test("image (sixel, cells, iterm2, info, kitty.*)", async (a) => {
    const { image } = TERM;
    a.eq(image.maxColors, 256);
    a.eq(image.chunkSize, 4096);

    const w = 8;
    const h = 8;
    const rgba = new Uint8Array(w * h * 4);
    for (let i = 0; i < w * h; i++) {
        rgba[i * 4] = (i * 17) & 255;
        rgba[i * 4 + 1] = (i * 31) & 255;
        rgba[i * 4 + 2] = (i * 7) & 255;
        rgba[i * 4 + 3] = 255;
    }

    for (const method of ["median", "fixed"]) {
        for (const dither of ["none", "ordered", "floyd"]) {
            const six = image.sixel({ width: w, height: h, data: rgba }, { colors: 16, method, dither });
            a.ok(six.startsWith("\x1bP") && six.endsWith("\x1b\\"));
            tr.hit("roundtrip", "sixel:" + method + "/" + dither);
        }
    }

    for (const mode of ["half", "quadrant", "braille"]) {
        const c = image.cells({ width: w, height: h, data: rgba }, { mode, columns: 4, rows: 4 });
        a.ok(c.length > 0);
        tr.hit("roundtrip", "cells:" + mode);
    }

    const png = await IMG.encode({ data: rgba, width: w, height: h, channels: 4 }, "png");
    a.deep(image.info(png), { width: w, height: h });
    const it2 = image.iterm2(png, { name: "img.png", width: 8, height: "auto", terminator: "bel" });
    a.ok(it2.startsWith("\x1b]1337;File="));

    const { kitty } = image;
    const tx = kitty.transmit(rgba, { format: "rgba", width: w, height: h, id: 1, compress: true, display: { columns: 4, rows: 2 } });
    a.ok(tx.startsWith("\x1b_G"));
    const txPng = kitty.transmit(png, { format: "png", id: 2 });
    a.ok(txPng.includes("f=100"));
    const fr = kitty.frame(rgba, { format: "rgba", width: w, height: h, id: 1, gap: 40 });
    a.ok(fr.includes("a=f"));
    const pl = kitty.place({ id: 1, placement: 1, columns: 4, rows: 2, z: 1 });
    a.ok(pl.includes("a=p"));
    const rm = kitty.remove({ what: "i", id: 1 });
    a.ok(rm.includes("a=d"));
    const an = kitty.animate({ id: 1, state: "loop", loops: 1, gap: 50 });
    a.ok(an.includes("a=a"));
    const cp = kitty.compose({ id: 1, from: 1, to: 2, width: 4, height: 4 });
    a.ok(cp.includes("a=c"));
    const qr = kitty.query({ id: 99, format: "rgb" });
    a.ok(qr.includes("a=q"));
    const rep = kitty.parseReply("\x1b_Gi=1,p=2;OK\x1b\\");
    a.eq(rep.ok, true);
    a.eq(rep.id, 1);
    a.eq(rep.placement, 2);
    a.eq(kitty.parseReply("not a reply"), null);
    const ph = kitty.placeholders({ id: 5, placement: 1, columns: 2, rows: 2, indexed: true });
    a.ok(ph.includes("\u{10EEEE}"));
    tr.hitN("roundtrip", 30, "image.kitty");
});

t.test("format (table, tree, wrap, box, markdown, ProgressBar, Spinner, StatusLine) and a11y", (a) => {
    const { format, a11y } = TERM;
    a11y.set(true);
    a.eq(a11y.enabled(), true);
    a.eq(a11y.settings().source, "option");
    a11y.set(false);
    a.eq(a11y.enabled(), false);
    a11y.set(null);
    a.eq(typeof a11y.color(), "boolean");

    const borders = ["simple", "none", "ascii", "unicode", "rounded", "heavy", "double"];
    for (const border of borders) {
        const tbl = format.table([["Alice", 10], ["Bob", 20]], { head: ["Name", "Score"], border, align: ["left", "right"], width: 40 });
        a.ok(tbl.includes("Alice") && tbl.includes("20"));
        tr.hit("roundtrip", "table:" + border);
    }
    const vtbl = format.table({ count: 5, row: (i) => ["r" + i, i * 10] }, { offset: 1, limit: 2, head: ["Row", "Val"], a11y: true });
    a.ok(vtbl.includes("r1") && vtbl.includes("r2") && !vtbl.includes("r0"));

    for (const guides of ["unicode", "rounded", "ascii"]) {
        const trStr = format.tree({ label: "root", children: ["a", { label: "b", children: ["c"] }] }, { guides, width: 40 });
        a.ok(trStr.includes("root") && trStr.includes("c"));
    }

    for (const algorithm of ["greedy", "optimal"]) {
        for (const align of ["left", "right", "center", "justify"]) {
            const lines = format.wrap("the quick brown fox jumps over the lazy dog", 15, { algorithm, align, indent: 2 });
            a.ok(lines.length >= 3);
            tr.hit("roundtrip", "wrap:" + algorithm + "/" + align);
        }
    }

    const bx = format.box("hello world", { title: "Box", border: "rounded", width: 20, padding: 1, align: "center" });
    a.ok(bx.includes("Box") && bx.includes("hello"));
    const md = format.markdown("# Title\n\n- **bold** and `code`\n\n| A | B |\n| - | - |\n| 1 | 2 |", { width: 60, ascii: true });
    a.ok(md.includes("Title") && md.includes("bold"));

    let now = 0;
    const pb = new format.ProgressBar({ total: 100, label: "Work", width: 10, clock: () => (now += 1000), a11y: false });
    a.ok(pb.update(50).includes("50%"));
    a.ok(pb.update(100).length > 0);
    a.eq(pb.done(), "");

    const sp = new format.Spinner({ text: "Spin", clock: () => (now += 100), a11y: false });
    a.ok(sp.start().length > 0);
    a.ok(sp.tick().length > 0);
    a.ok(sp.stop("Done").includes("Done"));

    const sl = new format.StatusLine({ width: 20, a11y: false });
    a.ok(sl.set("working").includes("working"));
    a.eq(sl.set("working"), "");
    a.ok(sl.done("finished").includes("finished"));
    tr.hitN("roundtrip", 30, "format.live");
});

t.test("prompt.fuzzy, prompt.List, Style, Layout, TableView, ListView, TextBuffer, Surface, Screen, tty/prompt errors", async (a) => {
    const { prompt, Style, Layout, TableView, ListView, TextBuffer, Surface, Screen, lineedit, tty } = TERM;

    const rng = makeRng(13801);
    const items = Array.from({ length: 100 }, (_, i) => `item_${i}_${String.fromCharCode(97 + (i % 26))}`);
    for (let i = 0; i < sanScale(140, 45); i++) {
        const q = String.fromCharCode(97 + rng.int(26));
        const matches = prompt.fuzzy(q, items, { limit: 10, positions: true });
        a.ok(matches.length > 0 && matches.length <= 10);
        for (let j = 1; j < matches.length; j++) a.ok(matches[j - 1].score >= matches[j].score);
        tr.hitN("random", 3, "prompt.fuzzy");
    }

    const lst = new prompt.List(["alpha", "beta", "gamma", "delta"], { multiple: true, disabled: [1], minSelected: 1, maxSelected: 2, wrap: true });
    a.eq(lst.size, 4);
    a.eq(lst.matches, 4);
    a.eq(lst.accept(), "min");
    lst.select(0, true);
    a.eq(lst.selected, 1);
    a.eq(lst.accept(), null);
    a.deep(lst.result(), [0]);
    lst.command("down");
    lst.goto(3);
    a.eq(lst.current, 3);
    a.ok(lst.setQuery("a") >= 2);
    const lv = lst.render(30, 5, { highlight: true, color: true });
    a.ok(lv.lines.length > 0);

    const ac = new AbortController();
    ac.abort();
    await a.rejects(prompt.text({ message: "hi", signal: ac.signal }), Error);
    await a.rejects(prompt.confirm({ message: "ok?", signal: ac.signal }), Error);
    await a.rejects(prompt.select({ message: "pick", choices: ["a", "b"], signal: ac.signal }), Error);
    await a.rejects(prompt.multiselect({ message: "pick", choices: ["a", "b"], signal: ac.signal }), Error);
    await a.rejects(prompt.search({ message: "find", choices: ["a", "b"], signal: ac.signal }), Error);
    await a.rejects(prompt.number({ message: "n", signal: ac.signal }), Error);
    await a.rejects(prompt.password({ message: "pw", signal: ac.signal }), Error);

    const st = new Style({ fg: "#00aaff", bold: true }).with({ italic: true });
    const lay = new Layout({ id: "root", direction: "row", children: [{ id: "left", width: 10 }, { id: "right", width: { fill: 1 } }] });
    a.eq(lay.update(40, 10), true);
    a.eq(lay.update(40, 10), false);
    a.eq(lay.rect("left").width, 10);
    a.eq(lay.inner("right").width, 30);

    const tv = new TableView({ columns: [{ key: "k", title: "K", width: 10 }, { key: "v", title: "V", width: 10, align: "right" }], head: st, selected: st });
    tv.move(1, 3);
    a.eq(tv.selected, 1);

    const lview = new ListView({ selected: st, match: st });
    a.ok(lview.filter(["foo", "bar", "foobar"], "fo") === 2);
    lview.move(1);

    const tb = new TextBuffer({ maxLines: 50, wrap: "word", markdown: false });
    tb.append("line one\nline two\nmatch here\n", st);
    a.ok(tb.lines >= 3);
    a.eq(tb.filter("match", st), 1);
    tb.filter("");
    tb.scrollBy(1);
    tb.follow = true;
    tb.clear();
    tb.close();

    const surf = new Surface(40, 12);
    surf.clear();
    surf.box({ x: 0, y: 0, width: 40, height: 12 }, "Demo", st);
    surf.text(2, 1, "Hello", st);
    surf.paragraph({ x: 2, y: 2, width: 20, height: 3 }, "Paragraph text wraps nicely here.", st);
    surf.table({ x: 2, y: 5, width: 24, height: 4 }, [{ k: "a", v: 1 }, { k: "b", v: 2 }, { k: "c", v: 3 }], tv);
    surf.list({ x: 26, y: 2, width: 12, height: 4 }, ["foo", "bar", "foobar"], lview);
    surf.progress({ x: 2, y: 9, width: 20, height: 1 }, 0.5, st);
    surf.spinner(25, 9, 2, st);
    const ed = new lineedit.Editor();
    ed.insert("hi");
    surf.input({ x: 2, y: 10, width: 20, height: 1 }, ed, "> ", st);
    surf.cursor(4, 10);
    const tb2 = new TextBuffer();
    tb2.append("buf line\n");
    surf.view({ x: 26, y: 7, width: 12, height: 3 }, tb2);
    a.ok(surf.toString({ trimEnd: true }).includes("Demo"));

    const scr = new Screen(40, 12);
    a.ok(scr.render(surf).length > 0);
    scr.close();
    surf.resize(20, 6);
    surf.close();
    tb2.close();
    ed.close();

    a.throws(() => tty.open({ path: "/nonexistent/tty/path" }), Error);
    tr.hitN("roundtrip", 50, "ui.surface/widgets");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
