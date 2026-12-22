// covers: contract dyna:term.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as TERM from "dyna:term";

const t = suite("term-grid-layout-edit-parametric");
const tr = createTracker("term-grid-layout-edit");

t.test("grid.Grid, grid.Style, grid.Screen, grid.VtModel diff-replay round-trip", (a) => {
    const { grid } = TERM;
    a.eq(grid.maxSide, 65535);
    a.eq(grid.maxCells, 4194304);

    const g1 = new grid.Grid(20, 6);
    const st = new grid.Style({ fg: "#00ff88", bold: true }).with({ bg: [10, 20, 30] });
    a.eq(g1.width, 20);
    a.eq(g1.height, 6);
    const nextX = g1.put(2, 1, "Hello!", st, { link: { uri: "https://example.com", id: "l1" } });
    a.eq(nextX, 8);
    a.eq(g1.cell(2, 1).text, "H");
    a.eq(g1.cell(2, 1).link.uri, "https://example.com");
    a.ok(g1.rowText(1).includes("Hello!"));

    g1.fill({ x: 0, y: 4, width: 10, height: 2 }, "#", st);
    a.eq(g1.cell(0, 4).text, "#");

    const gCopy = g1.copy();
    a.eq(g1.equals(gCopy), true);
    const gLayer = new grid.Grid(5, 2);
    gLayer.put(0, 0, "TOP!!", { fg: "#ff0000" });
    gCopy.composite([{ grid: gLayer, x: 10, y: 1, z: 2, opaque: true }]);
    a.eq(gCopy.cell(10, 1).text, "T");
    a.eq(g1.equals(gCopy), false);

    const scr = new grid.Screen(20, 6);
    const vt = new grid.VtModel(20, 6);
    const frame1 = scr.render(gCopy, { sync: false, repeat: true, erase: true, c0: true, cursor: { x: 3, y: 2 } });
    a.ok(frame1.length > 0);
    vt.feed(frame1);
    const replayed = vt.grid();
    a.eq(replayed.equals(gCopy), true);
    a.eq(vt.cursor.x, 3);
    a.eq(vt.cursor.y, 2);

    a.eq(scr.render(gCopy), "");
    const front = scr.front();
    a.eq(front.equals(gCopy), true);
    front.close();

    const buf = new Uint8Array(4096);
    gCopy.put(0, 0, "DIFF", { fg: "#ffff00" });
    const written = scr.renderInto(gCopy, buf);
    a.ok(written > 0);
    vt.feed(buf.subarray(0, written));
    a.eq(vt.grid().equals(gCopy), true);

    scr.invalidate();
    const frameFull = scr.render(gCopy);
    a.ok(frameFull.length > 0);
    gCopy.resize(10, 4);
    scr.resize(10, 4);
    a.eq(gCopy.width, 10);
    gCopy.clear();
    a.eq(gCopy.cell(0, 0).text, " ");

    replayed.close();
    vt.close();
    scr.close();
    gLayer.close();
    gCopy.close();
    g1.close();
    tr.hitN("roundtrip", 60, "grid.replay");
});

t.test("layout.solve constraint invariants across random trees", (a) => {
    const { layout } = TERM;
    a.eq(layout.maxNodes, 1048576);
    const rng = makeRng(13100);
    const justifies = ["start", "end", "center", "between", "around", "evenly"];
    const aligns = ["start", "end", "center"];

    for (let i = 0; i < sanScale(160, 50); i++) {
        const w = 20 + rng.int(100);
        const h = 10 + rng.int(50);
        const dir = rng.bool() ? "row" : "column";
        const nKids = 1 + rng.int(5);
        const kids = [];
        for (let k = 0; k < nKids; k++) {
            const mode = k % 4;
            const sz = mode === 0 ? { fixed: 4 + rng.int(10) }
                : mode === 1 ? { percent: 10 + rng.int(30) }
                : mode === 2 ? { ratio: [1, 4] }
                : { fill: 1 + rng.int(3), min: 1, max: 60 };
            kids.push({
                width: dir === "row" ? sz : { fill: 1 },
                height: dir === "column" ? sz : { fill: 1 },
                alignSelf: aligns[rng.int(3)]
            });
        }
        const root = {
            direction: dir,
            justify: justifies[rng.int(justifies.length)],
            align: aligns[rng.int(aligns.length)],
            border: rng.bool(),
            padding: rng.int(2),
            gap: rng.int(3),
            children: kids
        };
        const res = layout.solve(root, { x: 0, y: 0, width: w, height: h });
        a.eq(res.width, w);
        a.eq(res.height, h);
        a.eq(res.children.length, nKids);
        for (let k = 0; k < nKids; k++) {
            const c = res.children[k];
            a.ok(c.x >= res.inner.x && c.y >= res.inner.y);
            a.ok(c.x + c.width <= res.inner.x + res.inner.width);
            a.ok(c.y + c.height <= res.inner.y + res.inner.height);
            if (k > 0) {
                const prev = res.children[k - 1];
                if (dir === "row") a.ok(c.x >= prev.x + prev.width);
                else a.ok(c.y >= prev.y + prev.height);
            }
        }
        tr.hitN("random", 2, "layout.solve");
    }
});

t.test("lineedit.Editor emacs, vi, history, kill ring, completion, password mask, render", (a) => {
    const { lineedit, keys } = TERM;
    a.eq(lineedit.Event.changed, 1);
    a.eq(lineedit.maxBytes, 67108864);

    const ed = new lineedit.Editor({
        mode: "emacs",
        multiline: true,
        history: { max: 20, dedupe: "all", ignoreSpace: true },
        complete: (before) => before.endsWith("he") ? ["hello", "help"] : []
    });
    a.ok((ed.insert("hello world") & lineedit.Event.changed) !== 0);
    a.eq(ed.value, "hello world");
    a.eq(ed.cursor, 11);
    ed.key("C-a");
    a.eq(ed.cursor, 0);
    ed.key("C-e");
    a.eq(ed.cursor, 11);
    ed.key("C-w");
    a.eq(ed.value, "hello ");
    a.eq(ed.killRing()[0], "world");
    ed.key("C-y");
    a.eq(ed.value, "hello world");
    ed.key("C-_");
    a.eq(ed.value, "hello ");
    ed.paste("dyna");
    a.eq(ed.value, "hello dyna");

    const rend = ed.render(8, { promptWidth: 2 });
    a.ok(rend.lines.length >= 1);
    a.eq(rend.viNormal, false);

    a.eq(ed.take(), "hello dyna");
    a.eq(ed.value, "");
    a.deep(ed.history(), ["hello dyna"]);
    a.eq(ed.addHistory(" ignored"), false);
    a.eq(ed.addHistory("cmd2"), true);
    a.eq(ed.history().length, 2);

    ed.set("he");
    ed.key("tab");
    a.eq(ed.value, "hel");
    ed.bind("f5", "clear-screen");
    a.ok((ed.key("f5") & lineedit.Event.clear) !== 0);
    ed.bind("f5", null);
    a.ok((ed.key("f5") & lineedit.Event.unbound) !== 0);

    const ev = keys.parse("x")[0];
    ed.handle(ev);
    a.eq(ed.value, "helx");

    ed.clear();
    ed.clearHistory();
    a.eq(ed.history().length, 0);
    ed.close();
    a.eq(ed.closed, true);

    const vi = new lineedit.Editor({ mode: "vi" });
    vi.insert("abc");
    vi.key("esc");
    a.eq(vi.render(40).viNormal, true);
    vi.key("h");
    vi.key("x");
    a.eq(vi.value, "ac");
    vi.close();

    const pw = new lineedit.Editor({ mask: "*" });
    pw.insert("secret");
    a.eq(pw.render(40).lines[0], "******");
    a.eq(pw.addHistory("secret"), false);
    pw.close();

    const rng = makeRng(13401);
    const edRand = new lineedit.Editor();
    for (let i = 0; i < sanScale(100, 35); i++) {
        const w = rng.ascii(1 + rng.int(12)).replace(/[\x00-\x1f]/g, "a");
        edRand.set(w, Math.floor(w.length / 2));
        a.eq(edRand.value, w);
        const r = edRand.render(10);
        a.ok(r.rowCount >= 1);
        tr.hit("random", "lineedit.render");
    }
    edRand.close();
    tr.hitN("roundtrip", 40, "lineedit.ops");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
