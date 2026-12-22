// covers: contract dyna:term.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as TERM from "dyna:term";

const t = suite("term-ansi-vt-keys-parametric");
const tr = createTracker("term-ansi-vt-keys");

t.test("ansi colorDepth, sgr, paint, downsample, cursor/erase/scroll/mode/OSC/sanitize/strip", (a) => {
    const { ansi } = TERM;
    a.eq(ansi.reset, "\x1b[0m");
    a.ok([0, 4, 8, 24].includes(ansi.colorDepth(1)));
    a.throws(() => ansi.colorDepth(-1), RangeError);

    const rng = makeRng(12751);
    const depths = [0, 4, 8, 24];
    const underlines = [false, true, "none", "single", "double", "curly", "dotted", "dashed"];

    for (let i = 0; i < sanScale(120, 40); i++) {
        const r = rng.int(256);
        const g = rng.int(256);
        const b = rng.int(256);
        const hex = `#${r.toString(16).padStart(2, "0")}${g.toString(16).padStart(2, "0")}${b.toString(16).padStart(2, "0")}`;
        for (const d of depths) {
            const ds = ansi.downsample([r, g, b], d);
            if (d === 0) a.eq(ds, null);
            else if (d === 4) a.ok(typeof ds === "number" && ds >= 0 && ds <= 15);
            else if (d === 8) a.ok(typeof ds === "number" && ds >= 0 && ds <= 255);
            else a.eq(ds, hex);
        }
        const style = {
            fg: i % 3 === 0 ? [r, g, b] : i % 3 === 1 ? hex : rng.int(256),
            bg: i % 2 === 0 ? [255 - r, g, 0] : null,
            underlineColor: [r, 0, b],
            bold: rng.bool(),
            dim: rng.bool(),
            italic: rng.bool(),
            underline: underlines[i % underlines.length],
            blink: rng.bool(),
            inverse: rng.bool(),
            hidden: rng.bool(),
            strikethrough: rng.bool(),
            overline: rng.bool()
        };
        const prof = { depth: depths[i % 4], underlineStyles: true, underlineColor: true, overline: true, colon: i % 2 === 0 };
        const seq = ansi.sgr(style, prof);
        a.ok(seq.startsWith("\x1b[") && seq.endsWith("m"));
        const painted = ansi.paint("hello\x1b[31mworld", style, prof);
        a.eq(ansi.strip(painted).includes("hello"), true);
        a.eq(painted.includes("\x1b[31m"), false);
        tr.hitN("random", 3, "ansi.sgr/paint");
    }

    a.eq(ansi.cursorTo(3, 5), "\x1b[3;5H");
    a.eq(ansi.cursorMove("up", 0), "");
    a.eq(ansi.cursorMove("up", 2), "\x1b[2A");
    a.eq(ansi.cursorMove("down", 2), "\x1b[2B");
    a.eq(ansi.cursorMove("forward", 2), "\x1b[2C");
    a.eq(ansi.cursorMove("back", 2), "\x1b[2D");
    a.eq(ansi.cursorColumn(10), "\x1b[10G");
    a.ok(ansi.cursorSave().length > 0);
    a.ok(ansi.cursorRestore().length > 0);
    a.ok(ansi.cursorVisible(true) !== ansi.cursorVisible(false));
    for (const sh of ["default", "block", "underline", "bar"]) {
        a.ok(ansi.cursorShape(sh, true).startsWith("\x1b["));
    }
    for (const em of ["below", "above", "all", "scrollback"]) a.ok(ansi.eraseDisplay(em).startsWith("\x1b["));
    for (const el of ["end", "start", "all"]) a.ok(ansi.eraseLine(el).startsWith("\x1b["));
    a.eq(ansi.eraseChars(4), "\x1b[4X");
    a.eq(ansi.scroll(0), "");
    a.eq(ansi.scroll(3), "\x1b[3S");
    a.eq(ansi.scroll(-3), "\x1b[3T");
    a.eq(ansi.scrollRegion(2, 10), "\x1b[2;10r");
    a.eq(ansi.scrollRegion(), "\x1b[r");
    for (const m of ["wrap", "cursor", "mouse", "mouseDrag", "mouseAny", "focus", "mouseSgr", "altScreen", "paste", "sync", "graphemes", "colorScheme", "resize"]) {
        a.ok(ansi.mode(m, true).endsWith("h"));
        a.ok(ansi.mode(m, false).endsWith("l"));
    }
    a.ok(ansi.mode(4, true, false).startsWith("\x1b[4"));
    a.ok(ansi.softReset().length > 0);

    const hl = ansi.hyperlink("https://example.com", { id: "id_1" });
    a.ok(hl.includes("https://example.com"));
    a.ok(ansi.hyperlinkEnd().startsWith("\x1b]8;"));
    a.ok(ansi.link("click", "https://example.com").includes("click"));
    a.throws(() => ansi.hyperlink("javascript:alert(1)"), TypeError);

    a.ok(ansi.notify("done").includes("done"));
    a.ok(ansi.notify("done", { title: "Job" }).includes("Job"));
    for (const st of ["remove", "normal", "error", "indeterminate", "warning"]) {
        a.ok(ansi.progress(st, 50).startsWith("\x1b]9;4;"));
    }
    a.ok(ansi.mark("prompt").includes("133;A"));
    a.ok(ansi.mark("done", { exitCode: 0 }).includes("133;D;0"));
    a.ok(ansi.cwd("/tmp/hello world").includes("hello%20world"));
    a.ok(ansi.clipboard("copied", "c").includes("\x1b]52;c;"));

    a.eq(ansi.sanitize("a\x00b\u202Ec\n\t", { keepNewlines: true, keepTabs: true }), "abc\n\t");
    a.eq(ansi.sanitize("a\x1b[31mb", { stripSequences: true }), "ab");
    a.eq(ansi.strip("\x1b[1;31mhi\x1b[0m"), "hi");
    tr.hitN("edge", 50, "ansi.controls");
});

t.test("vtparse streaming and one-shot parity + keys encode/decode round-trips", (a) => {
    const { vtparse, keys } = TERM;
    a.eq(vtparse.maxFeedBytes, 262144);
    a.eq(keys.maxFeedBytes, 262144);
    a.eq(keys.Mod.ctrl, 4);

    const stream = "hello\x1b[1;38:2::255:0:128mworld\x1b]8;;https://a.b\x07link\x1b]8;;\x1b\\\x1bP1$r0m\x1b\\\x1b_Gi=1;OK\x1b\\";
    const full = vtparse.parse(stream);
    a.ok(full.some((e) => e.type === "csi" && e.final === "m"));
    a.ok(full.some((e) => e.type === "osc" && e.code === 8));
    a.ok(full.some((e) => e.type === "dcs-start"));
    a.ok(full.some((e) => e.type === "apc"));

    const rng = makeRng(12752);
    const bytes = new TextEncoder().encode(stream);
    for (let i = 0; i < sanScale(40, 15); i++) {
        const p = new vtparse.Parser({ maxOsc: 4096, maxApc: 4096, maxDcs: 4096, c1: false });
        const evs = [];
        let pos = 0;
        while (pos < bytes.length) {
            const step = 1 + rng.int(8);
            evs.push(...p.feed(bytes.subarray(pos, pos + step)));
            pos += step;
        }
        evs.push(...p.end());
        a.eq(evs.filter((e) => e.type === "csi").length, full.filter((e) => e.type === "csi").length);
        p.reset();
        p.close();
        a.eq(p.closed, true);
        tr.hitN("random", 2, "vtparse.stream");
    }

    const keyInputs = [
        { key: "a", mods: 0 },
        { key: "a", mods: keys.Mod.ctrl },
        { key: "up", mods: 0 },
        { key: "f1", mods: keys.Mod.shift },
        { key: "enter", mods: keys.Mod.alt },
        { key: "tab", mods: keys.Mod.shift },
        { key: "escape", mods: 0 },
        { key: "home", mods: keys.Mod.ctrl }
    ];
    for (const ki of keyInputs) {
        for (const kitty of [0, 1, 3]) {
            const enc = keys.encodeKey(ki, { kitty, modifyOtherKeys: 2, appCursor: false });
            if (enc) {
                const dec = keys.parse(enc);
                a.ok(dec.length >= 1 && dec[0].type === "key");
                a.eq(dec[0].key, ki.key);
            }
            tr.hit("roundtrip", "keys.encodeKey");
        }
    }

    for (let i = 0; i < sanScale(60, 20); i++) {
        const x = rng.int(200);
        const y = rng.int(100);
        const btn = 1 + rng.int(3);
        const ms = keys.encodeMouse({ action: "press", button: btn, x, y, mods: 0 });
        const md = keys.parse(ms);
        a.eq(md.length, 1);
        a.eq(md[0].type, "mouse");
        a.eq(md[0].x, x);
        a.eq(md[0].y, y);
        a.eq(md[0].button, btn);

        const rs = keys.encodeResize(24 + (i % 40), 80 + (i % 80), 800, 600);
        const rd = keys.parse(rs);
        a.eq(rd[0].type, "resize");
        a.eq(rd[0].rows, 24 + (i % 40));
        tr.hitN("random", 2, "keys.mouse/resize");
    }

    a.eq(keys.parse(keys.encodeFocus(true))[0].focused, true);
    a.eq(keys.parse(keys.encodeFocus(false))[0].focused, false);
    const pe = keys.parse(keys.encodePaste("hello\nworld"));
    a.eq(pe[0].type, "paste");
    a.eq(pe[0].text, "hello\nworld");

    const dec = new keys.Decoder({ maxPaste: 4096, maxString: 4096 });
    dec.expectCursorReport(true);
    const cr = dec.feed("\x1b[12;34R");
    a.eq(cr[0].type, "reply");
    a.eq(cr[0].kind, "cursor");
    a.eq(cr[0].row, 12);
    a.eq(cr[0].column, 34);
    a.eq(dec.feed("\x1b").length, 0);
    a.eq(dec.flush()[0].key, "escape");
    dec.end();
    dec.reset();
    dec.close();
    a.eq(dec.closed, true);
    tr.hitN("edge", 15, "keys.Decoder");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
