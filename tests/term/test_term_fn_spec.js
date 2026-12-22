// covers: contract dyna:term.* -- spec for ansi, vtparse, keys, tty, grid, layout, lineedit, image, prompt, format, TUI
import {
    ansi,
    vtparse,
    keys,
    tty,
    grid,
    layout,
    lineedit,
    image,
    prompt,
    format,
    a11y,
    Style,
    Layout,
    TableView,
    ListView,
    TextBuffer,
    Surface,
    Screen,
    App,
} from "dyna:term";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:term");

// Minimal valid 1x1 RGBA PNG (67 bytes) for image.info / iterm2 / kitty tests.
const MINI_PNG = new Uint8Array([
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
    0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4,
    0x89, 0x00, 0x00, 0x00, 0x0a, 0x49, 0x44, 0x41,
    0x54, 0x78, 0x9c, 0x63, 0x00, 0x01, 0x00, 0x00,
    0x05, 0x00, 0x01, 0x0d, 0x0a, 0x2d, 0xb4, 0x00,
    0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae,
    0x42, 0x60, 0x82,
]);

// ============================================================================
// ansi namespace
// ============================================================================
m.cls("ansi", (c) => {
    c.fn("sgr_paint_downsample_colorDepth", (t) => {
        t.it("encodes SGR styles, profiles, paint sanitization, downsample, and colorDepth", (a) => {
            a.expect(ansi.reset).toBe("\x1b[0m");
            const d = ansi.colorDepth(1);
            a.expect([0, 4, 8, 24]).toContain(d);
            a.expect(() => ansi.colorDepth(-1)).toThrow(RangeError);

            a.expect(ansi.sgr()).toBe("\x1b[0m");
            a.expect(ansi.sgr(null)).toBe("\x1b[0m");
            const full = ansi.sgr(
                {
                    fg: "#ff8040",
                    bg: [10, 20, 30],
                    underlineColor: 196,
                    bold: true,
                    dim: true,
                    italic: true,
                    underline: "curly",
                    blink: true,
                    inverse: true,
                    hidden: true,
                    strikethrough: true,
                    overline: true,
                },
                { depth: 24, underlineStyles: true, underlineColor: true, overline: true, colon: true }
            );
            a.expect(full.startsWith("\x1b[0;")).toBe(true);
            a.expect(full.endsWith("m")).toBe(true);
            a.expect(full).toContain("38:2::255:128:64");
            a.expect(full).toContain("4:3");

            // Depth 0 drops colors; underlineStyles false degrades curly to plain underline.
            const degraded = ansi.sgr(
                { fg: "#ff0000", underline: "curly", overline: true },
                { depth: 0, underlineStyles: false, underlineColor: false, overline: false }
            );
            a.expect(degraded).not.toContain("38;");
            a.expect(degraded).not.toContain("4:3");
            a.expect(degraded).not.toContain("53");

            // paint sanitizes ESC injection while keeping newlines and tabs.
            const painted = ansi.paint("hi\x1b[31m\nthere\t!", { bold: true });
            a.expect(painted).toContain("\nthere\t!");
            a.expect(painted.endsWith(ansi.reset)).toBe(true);
            a.expect(painted.slice(ansi.sgr({ bold: true }).length, -ansi.reset.length)).not.toContain("\x1b");

            // downsample across all depths and color representations.
            a.expect(ansi.downsample("#ff0000", 0)).toBeNull();
            const d4 = ansi.downsample("#f00", 4);
            a.expect(typeof d4).toBe("number");
            a.expect(d4).toBeGreaterThanOrEqual(0);
            a.expect(d4).toBeLessThanOrEqual(15);
            const d8 = ansi.downsample([0, 255, 0], 8);
            a.expect(typeof d8).toBe("number");
            a.expect(d8).toBeGreaterThanOrEqual(0);
            a.expect(d8).toBeLessThanOrEqual(255);
            a.expect(ansi.downsample([1, 2, 3], 24)).toBe("#010203");
            a.expect(ansi.downsample(null, 24)).toBeNull();

            a.expect(() => ansi.sgr({ bogus: 1 })).toThrow(TypeError);
            a.expect(() => ansi.sgr({}, { bogus: 1 })).toThrow(TypeError);
            a.expect(() => ansi.downsample("#ff0000", 16)).toThrow(RangeError);
            verify.hostileArgs(a, (x) => ansi.sgr(x));
        });
    });

    c.fn("cursor_erase_scroll_mode", (t) => {
        t.it("encodes cursor, erase, scroll, mode, and softReset sequences", (a) => {
            a.expect(ansi.cursorTo(3, 5)).toBe("\x1b[3;5H");
            a.expect(ansi.cursorMove("up", 0)).toBe("");
            a.expect(ansi.cursorMove("up", 2)).toBe("\x1b[2A");
            a.expect(ansi.cursorMove("down", 1)).toBe("\x1b[1B");
            a.expect(ansi.cursorMove("forward", 4)).toBe("\x1b[4C");
            a.expect(ansi.cursorMove("back", 3)).toBe("\x1b[3D");
            a.expect(ansi.cursorColumn(10)).toBe("\x1b[10G");
            a.expect(ansi.cursorSave()).toBe("\x1b7");
            a.expect(ansi.cursorRestore()).toBe("\x1b8");
            a.expect(ansi.cursorVisible(true)).toBe("\x1b[?25h");
            a.expect(ansi.cursorVisible(false)).toBe("\x1b[?25l");
            a.expect(ansi.cursorShape("default")).toBe("\x1b[0 q");
            a.expect(ansi.cursorShape("block", true)).toBe("\x1b[1 q");
            a.expect(ansi.cursorShape("block", false)).toBe("\x1b[2 q");
            a.expect(ansi.cursorShape("underline", true)).toBe("\x1b[3 q");
            a.expect(ansi.cursorShape("bar", false)).toBe("\x1b[6 q");

            a.expect(ansi.eraseDisplay("below")).toBe("\x1b[0J");
            a.expect(ansi.eraseDisplay("above")).toBe("\x1b[1J");
            a.expect(ansi.eraseDisplay("all")).toBe("\x1b[2J");
            a.expect(ansi.eraseDisplay("scrollback")).toBe("\x1b[3J");
            a.expect(ansi.eraseLine("end")).toBe("\x1b[0K");
            a.expect(ansi.eraseLine("start")).toBe("\x1b[1K");
            a.expect(ansi.eraseLine("all")).toBe("\x1b[2K");
            a.expect(ansi.eraseChars(5)).toBe("\x1b[5X");

            a.expect(ansi.scroll(0)).toBe("");
            a.expect(ansi.scroll(3)).toBe("\x1b[3S");
            a.expect(ansi.scroll(-2)).toBe("\x1b[2T");
            a.expect(ansi.scrollRegion()).toBe("\x1b[r");
            a.expect(ansi.scrollRegion(2, 20)).toBe("\x1b[2;20r");
            a.expect(() => ansi.scrollRegion(2)).toThrow(TypeError);
            a.expect(() => ansi.scrollRegion(5, 5)).toThrow(RangeError);

            a.expect(ansi.mode("altScreen", true)).toBe("\x1b[?1049h");
            a.expect(ansi.mode("paste", false)).toBe("\x1b[?2004l");
            a.expect(ansi.mode(4, true, false)).toBe("\x1b[4h");
            a.expect(ansi.softReset()).toBe("\x1b[!p");

            a.expect(() => ansi.cursorTo(0, 1)).toThrow(RangeError);
            a.expect(() => ansi.eraseChars(0)).toThrow(RangeError);
        });
    });

    c.fn("osc_and_sanitize", (t) => {
        t.it("encodes OSC 8/9/777/9;4/133/7/52 sequences and sanitizes/strips unsafe text", (a) => {
            const hl = ansi.hyperlink("https://example.com/a", { id: "id-1" });
            a.expect(hl).toContain("id=id-1");
            a.expect(hl).toContain("https://example.com/a");
            a.expect(ansi.hyperlinkEnd()).toBe("\x1b]8;;\x1b\\");
            const linked = ansi.link("click", "https://example.com", { schemes: ["https"] });
            a.expect(linked).toContain("click");
            a.expect(() => ansi.hyperlink("javascript:alert(1)")).toThrow(TypeError);

            a.expect(ansi.notify("build done")).toContain("\x1b]9;build done");
            a.expect(ansi.notify("body", { title: "Title" })).toContain("\x1b]777;notify;Title;body");
            a.expect(() => ansi.notify("4;1;50")).toThrow(TypeError);

            a.expect(ansi.progress("remove")).toContain("\x1b]9;4;0");
            a.expect(ansi.progress("normal", 42)).toContain("\x1b]9;4;1;42");
            a.expect(ansi.progress("error", 10)).toContain("\x1b]9;4;2;10");
            a.expect(ansi.progress("indeterminate")).toContain("\x1b]9;4;3");
            a.expect(ansi.progress("warning", 80)).toContain("\x1b]9;4;4;80");

            a.expect(ansi.mark("prompt")).toContain("\x1b]133;A");
            a.expect(ansi.mark("input")).toContain("\x1b]133;B");
            a.expect(ansi.mark("output")).toContain("\x1b]133;C");
            a.expect(ansi.mark("done", { exitCode: 0, options: "k=v" })).toContain("\x1b]133;D;0;k=v");

            a.expect(ansi.cwd("/tmp/a b", "localhost")).toContain("file://localhost/tmp/a%20b");
            a.expect(ansi.clipboard("hello", "c")).toBe("\x1b]52;c;aGVsbG8=\x1b\\");
            a.expect(ansi.clipboard(new Uint8Array([65, 66]), "p")).toBe("\x1b]52;p;QUI=\x1b\\");

            // sanitize drops C0, ESC, and bidi controls; strip removes whole escape sequences.
            a.expect(ansi.sanitize("a\x00\x07\u202eb")).toBe("ab");
            a.expect(ansi.sanitize("a\nb\tc", { keepNewlines: true, keepTabs: true })).toBe("a\nb\tc");
            a.expect(ansi.sanitize("\x07", { visible: true })).toBe("\u2407");
            a.expect(ansi.strip("\x1b[31mred\x1b[0m\nline2")).toBe("red\nline2");
        });
    });
});

// ============================================================================
// vtparse namespace
// ============================================================================
m.cls("vtparse", (c) => {
    c.fn("parse_and_Parser", (t) => {
        t.it("parses text, exec, esc, csi, osc, apc, pm, sos, dcs and matches across chunk splits", (a) => {
            a.expect(vtparse.maxFeedBytes).toBe(262144);
            const stream = "hi\x07\x1b7\x1b[38:2::1:2:3;1m\x1b]0;title\x07\x1bP1;2qdata\x1b\\\x1b_apc\x1b\\\x1b^pm\x1b\\\x1bXsos\x1b\\";
            const whole = vtparse.parse(stream);
            const types = whole.map((e) => e.type);
            a.expect(types).toContain("text");
            a.expect(types).toContain("exec");
            a.expect(types).toContain("esc");
            a.expect(types).toContain("csi");
            a.expect(types).toContain("osc");
            a.expect(types).toContain("dcs-start");
            a.expect(types).toContain("dcs-data");
            a.expect(types).toContain("dcs-end");
            a.expect(types).toContain("apc");
            a.expect(types).toContain("pm");
            a.expect(types).toContain("sos");

            // Streaming byte-by-byte produces identical non-text events and identical joined text.
            const parser = new vtparse.Parser({ maxOsc: 64, maxApc: 64, maxDcs: 64, c1: false });
            try {
                a.expect(parser.closed).toBe(false);
                const streamed = [];
                for (let i = 0; i < stream.length; i++) {
                    streamed.push(...parser.feed(stream[i]));
                }
                streamed.push(...parser.end());
                const joinText = (evs) => evs.filter((e) => e.type === "text").map((e) => e.text).join("");
                a.expect(joinText(streamed)).toBe("hi");

                // Overflow when OSC exceeds maxOsc.
                const ov = parser.feed("\x1b]0;" + "x".repeat(80) + "\x07");
                a.expect(ov.some((e) => e.type === "overflow" || (e.type === "osc" && e.term === "limit"))).toBe(true);

                parser.reset();
                a.expect(parser.feed("ok")).toEqual([{ type: "text", text: "ok" }]);
            } finally {
                parser[Symbol.dispose]();
            }
            a.expect(parser.closed).toBe(true);
            a.expect(() => parser.feed("a")).toThrow(TypeError);
            verify.hostileArgs(a, (x) => vtparse.parse(x));
        });
    });
});

// ============================================================================
// keys namespace
// ============================================================================
m.cls("keys", (c) => {
    c.fn("encode_parse_Decoder", (t) => {
        t.it("roundtrips keys, mouse, focus, resize, paste and streams via keys.Decoder", (a) => {
            a.expect(keys.maxFeedBytes).toBe(262144);
            a.expect(keys.Mod.shift).toBe(1);
            a.expect(keys.Mod.alt).toBe(2);
            a.expect(keys.Mod.ctrl).toBe(4);
            a.expect(keys.Mod.super).toBe(8);
            a.expect(keys.Mod.hyper).toBe(16);
            a.expect(keys.Mod.meta).toBe(32);
            a.expect(keys.Mod.capsLock).toBe(64);
            a.expect(keys.Mod.numLock).toBe(128);

            // Key encode & parse roundtrip (kitty mode).
            const kBytes = keys.encodeKey(
                { key: "a", mods: keys.Mod.ctrl | keys.Mod.shift, action: "press" },
                { kitty: 3 }
            );
            a.expect(typeof kBytes).toBe("string");
            const kParsed = keys.parse(kBytes);
            a.expect(kParsed.length).toBe(1);
            a.expect(kParsed[0].type).toBe("key");
            a.expect(kParsed[0].key).toBe("a");
            a.expect(kParsed[0].mods).toBe(keys.Mod.ctrl | keys.Mod.shift);

            // Mouse encode & parse roundtrip.
            const mBytes = keys.encodeMouse({ action: "press", button: 1, x: 12, y: 7, mods: keys.Mod.alt });
            const mParsed = keys.parse(mBytes);
            a.expect(mParsed[0]).toMatchObject({ type: "mouse", action: "press", button: 1, x: 12, y: 7, mods: keys.Mod.alt });

            // Focus, resize, paste roundtrips.
            a.expect(keys.parse(keys.encodeFocus(true))[0]).toEqual({ type: "focus", focused: true });
            a.expect(keys.parse(keys.encodeFocus(false))[0]).toEqual({ type: "focus", focused: false });
            a.expect(keys.parse(keys.encodeResize(24, 80, 640, 480))[0]).toEqual({
                type: "resize",
                rows: 24,
                cols: 80,
                pixelWidth: 640,
                pixelHeight: 480,
            });
            const pParsed = keys.parse(keys.encodePaste("hello\nworld"));
            a.expect(pParsed[0]).toMatchObject({ type: "paste", text: "hello\nworld", truncated: false, unterminated: false });

            // Streaming Decoder with flush(), end(), reset(), expectCursorReport().
            const dec = new keys.Decoder({ maxPaste: 1024, maxString: 1024, rawPaste: false });
            try {
                a.expect(dec.closed).toBe(false);
                // Lone ESC waits until flush().
                a.expect(dec.feed("\x1b")).toEqual([]);
                const flushed = dec.flush();
                a.expect(flushed[0]).toMatchObject({ type: "key", key: "escape" });

                dec.expectCursorReport(true);
                const cpr = dec.feed("\x1b[12;34R");
                a.expect(cpr[0]).toEqual({ type: "reply", kind: "cursor", row: 12, column: 34 });

                dec.reset();
                a.expect(dec.end()).toEqual([]);
            } finally {
                dec.close();
            }
            a.expect(dec.closed).toBe(true);
            a.expect(() => dec.feed("a")).toThrow(TypeError);
            verify.hostileArgs(a, (x) => keys.parse(x));
        });
    });
});

// ============================================================================
// tty namespace
// ============================================================================
m.cls("tty", (c) => {
    c.fn("open_and_Tty", (t) => {
        t.it("forbids new tty.Tty(), validates OpenOptions, and fails cleanly on non-tty paths", (a) => {
            a.expect(() => new tty.Tty()).toThrow(TypeError);
            a.expect(() => tty.open({ unknownKey: 1 })).toThrow(TypeError);
            a.expect(() => tty.open({ escapeMs: -1 })).toThrow(RangeError);
            a.expect(() => tty.open({ escapeMs: 1001 })).toThrow(RangeError);
            a.expect(() => tty.open({ maxWrite: 10 })).toThrow(RangeError);
            a.expect(() => tty.open({ path: "/dev/null" })).toThrow(Error);
            a.expect(() => tty.open({ path: "/no/such/tty_device_xyz" })).toThrow(Error);
            verify.hostileArgs(a, (x) => tty.open(x));
        });
    });
});

// ============================================================================
// grid namespace (Grid, Style, Screen, VtModel)
// ============================================================================
m.cls("grid", (c) => {
    c.fn("Grid_Style_Screen_VtModel", (t) => {
        t.it("manipulates cells, composites layers, diffs via Screen, and replays faithfully in VtModel", (a) => {
            a.expect(grid.maxSide).toBe(65535);
            a.expect(grid.maxCells).toBe(4194304);

            const baseStyle = new grid.Style({ fg: "#00ff00", bold: true });
            const altStyle = baseStyle.with({ bg: 235 });

            const g = new grid.Grid(12, 4, { ambiguousWide: false });
            const overlay = new grid.Grid(6, 2);
            const screen = new grid.Screen(12, 4);
            const model = new grid.VtModel(12, 4, { ambiguousWide: false, legacy: false });
            try {
                a.expect(g.width).toBe(12);
                a.expect(g.height).toBe(4);
                const endCol = g.put(0, 0, "Hello", altStyle, {
                    clip: { x: 0, y: 0, width: 12, height: 4 },
                    link: { uri: "https://example.com", id: "L1" },
                });
                a.expect(endCol).toBe(5);
                a.expect(g.rowText(0).startsWith("Hello")).toBe(true);

                const c0 = g.cell(0, 0);
                a.expect(c0.text).toBe("H");
                a.expect(c0.width).toBe(1);
                a.expect(c0.link).toEqual({ uri: "https://example.com", id: "L1" });

                g.fill({ x: 0, y: 1, width: 4, height: 1 }, "#", baseStyle);
                a.expect(g.rowText(1).startsWith("####")).toBe(true);

                overlay.put(0, 0, "OVR", { fg: "#ff0000" });
                g.composite([{ grid: overlay, x: 2, y: 2, z: 1, opaque: false }]);
                a.expect(g.rowText(2).slice(2, 5)).toBe("OVR");

                const copy = g.copy();
                a.expect(g.equals(copy)).toBe(true);
                copy.clear();
                a.expect(g.equals(copy)).toBe(false);
                copy.close();

                // Screen.render + VtModel replay equivalence.
                const frame = screen.render(g, { sync: true, repeat: true, erase: true, cursor: { x: 0, y: 0 } });
                a.expect(frame.length).toBeGreaterThan(0);
                // Second render with no changes returns "".
                a.expect(screen.render(g)).toBe("");

                model.feed(frame);
                const replayed = model.grid();
                a.expect(replayed.equals(g)).toBe(true);
                a.expect(model.cursor).toEqual({ x: 0, y: 0, visible: true });
                replayed.close();

                // invalidate + renderInto into Uint8Array.
                screen.invalidate();
                const buf = new Uint8Array(8192);
                const written = screen.renderInto(g, buf, { cursor: "hide" });
                a.expect(written).toBeGreaterThan(0);
                a.expect(written).toBeLessThanOrEqual(buf.length);

                const frontCopy = screen.front();
                a.expect(frontCopy.equals(g)).toBe(true);
                frontCopy.close();

                // Resize both Grid and Screen.
                g.resize(8, 2);
                screen.resize(8, 2);
                a.expect(g.width).toBe(8);
                a.expect(screen.height).toBe(2);
                a.expect(() => g.cell(99, 0)).toThrow(RangeError);
            } finally {
                model.close();
                screen.close();
                overlay.close();
                g.close();
            }
            a.expect(g.closed).toBe(true);
            a.expect(() => g.rowText(0)).toThrow(TypeError);
        });
    });
});

// ============================================================================
// layout namespace
// ============================================================================
m.cls("layout", (c) => {
    c.fn("solve", (t) => {
        t.it("solves row/column constraints with fixed, percent, ratio, fill, border, padding, gap, justify, align", (a) => {
            a.expect(layout.maxNodes).toBe(1048576);
            a.expect(layout.maxSize).toBe(1073741823);
            a.expect(layout.maxWeight).toBe(1024);

            const res = layout.solve(
                {
                    direction: "row",
                    border: true,
                    padding: [1, 1, 1, 1],
                    gap: 2,
                    justify: "between",
                    align: "center",
                    children: [
                        { width: { fixed: 10 }, height: { percent: 50 } },
                        { width: { ratio: [1, 4] }, height: { fill: 1, min: 2, max: 10 }, alignSelf: "end" },
                        { width: { fill: 1 }, height: { fill: 1 } },
                    ],
                },
                { x: 0, y: 0, width: 60, height: 20 }
            );
            a.expect(res.width).toBe(60);
            a.expect(res.height).toBe(20);
            a.expect(res.inner).toEqual({ x: 2, y: 2, width: 56, height: 16 });
            a.expect(res.children.length).toBe(3);
            a.expect(res.children[0].width).toBe(10);
            a.expect(res.children[0].height).toBe(8);
            // Non-overlapping in row direction.
            a.expect(res.children[0].x + res.children[0].width).toBeLessThanOrEqual(res.children[1].x);
            a.expect(res.children[1].x + res.children[1].width).toBeLessThanOrEqual(res.children[2].x);

            a.expect(() => layout.solve({ unknownProp: 1 }, { width: 10, height: 10 })).toThrow(TypeError);
            verify.hostileArgs(a, (x) => layout.solve(x, { width: 10, height: 10 }));
        });
    });
});

// ============================================================================
// lineedit namespace
// ============================================================================
m.cls("lineedit", (c) => {
    c.fn("Editor", (t) => {
        t.it("handles editing, history, kill ring, completion, bind, handle, render, vi mode, and password mask", (a) => {
            a.expect(lineedit.maxBytes).toBe(67108864);
            a.expect(lineedit.Event.changed).toBe(1);
            a.expect(lineedit.Event.accept).toBe(2);
            a.expect(lineedit.Event.cancel).toBe(4);
            a.expect(lineedit.Event.eof).toBe(8);

            const ed = new lineedit.Editor({
                mode: "emacs",
                multiline: true,
                wordWrap: true,
                maxBytes: 4096,
                maxPaste: 1024,
                undoBytes: 4096,
                killRing: 10,
                killBytes: 4096,
                tabWidth: 4,
                history: { max: 50, maxBytes: 4096, dedupe: "all", ignoreSpace: true },
                complete: (before) => ({ items: [`${before}foo`, `${before}bar`] }),
                menu: true,
            });
            try {
                a.expect(ed.closed).toBe(false);
                const ev1 = ed.insert("hello world");
                a.expect((ev1 & lineedit.Event.changed) !== 0).toBe(true);
                a.expect(ed.value).toBe("hello world");
                a.expect(ed.cursor).toBe(11);

                // Kill word and check killRing, then yank back.
                ed.key("C-w");
                a.expect(ed.killRing().length).toBeGreaterThan(0);
                ed.key("C-y");
                a.expect(ed.value).toBe("hello world");

                // Paste, set, render, handle InputEvent.
                ed.paste("!");
                a.expect(ed.value).toBe("hello world!");
                ed.set("abc", 1);
                a.expect(ed.value).toBe("abc");
                a.expect(ed.cursor).toBe(1);

                const rendered = ed.render(20, { promptWidth: 2, rows: 5 });
                a.expect(rendered.lines.length).toBeGreaterThan(0);
                a.expect(rendered.viNormal).toBe(false);

                const handled = ed.handle({ type: "key", key: "x", action: "press", mods: 0, text: "x" });
                a.expect((handled & lineedit.Event.changed) !== 0).toBe(true);
                a.expect(ed.value).toBe("axbc");

                // Completion in menu mode.
                ed.set("t");
                ed.key("tab");
                a.expect(ed.value === "tfoo" || ed.value === "tbar").toBe(true);

                // Custom key binding.
                ed.bind("f5", "beginning-of-line");
                ed.key("f5");
                a.expect(ed.cursor).toBe(0);
                ed.bind("f5", null);

                // History (ignoreSpace skips leading space).
                a.expect(ed.addHistory(" secret")).toBe(false);
                a.expect(ed.addHistory("cmd1")).toBe(true);
                a.expect(ed.addHistory("cmd2")).toBe(true);
                a.expect(ed.history()).toEqual(["cmd1", "cmd2"]);

                ed.set("cmd3");
                a.expect(ed.take()).toBe("cmd3");
                a.expect(ed.value).toBe("");
                a.expect(ed.history()).toEqual(["cmd1", "cmd2", "cmd3"]);
                ed.clearHistory();
                a.expect(ed.history()).toEqual([]);

                ed.set("tmp");
                ed.clear();
                a.expect(ed.value).toBe("");
            } finally {
                ed.close();
            }
            a.expect(ed.closed).toBe(true);

            // Password mask mode hides text in render and disables history.
            const pw = new lineedit.Editor({ mask: "*" });
            try {
                pw.insert("pass");
                a.expect(pw.render(20).lines[0]).toBe("****");
                a.expect(pw.addHistory("pass")).toBe(false);
            } finally {
                pw[Symbol.dispose]();
            }
        });
    });
});

// ============================================================================
// image namespace (sixel, cells, iterm2, info, kitty.*)
// ============================================================================
m.cls("image", (c) => {
    c.fn("sixel_cells_iterm2_info", (t) => {
        t.it("encodes sixel, cells (half/quadrant/braille), iterm2, and inspects PNG info", (a) => {
            a.expect(image.maxSide).toBe(65535);
            a.expect(image.maxPixels).toBe(33554432);
            a.expect(image.maxBytes).toBe(134217728);
            a.expect(image.maxColors).toBe(256);
            a.expect(image.maxPlaceholders).toBe(297);
            a.expect(image.chunkSize).toBe(4096);

            const pixels = new Uint8Array([
                255, 0, 0, 255, 0, 255, 0, 255,
                0, 0, 255, 255, 255, 255, 0, 128,
            ]);
            const img = { width: 2, height: 2, data: pixels, format: "rgba" };

            const s1 = image.sixel(img, { colors: 8, method: "median", dither: "none", alphaCutoff: 128 });
            a.expect(s1.startsWith("\x1bP")).toBe(true);
            a.expect(s1.endsWith("\x1b\\")).toBe(true);
            const s2 = image.sixel(img, { colors: 16, method: "fixed", dither: "ordered", background: [0, 0, 0] });
            a.expect(s2.startsWith("\x1bP")).toBe(true);

            for (const mode of ["half", "quadrant", "braille"]) {
                const rendered = image.cells(img, { mode, columns: 2, rows: 2, profile: { depth: 24 } });
                a.expect(typeof rendered).toBe("string");
                a.expect(rendered.length).toBeGreaterThan(0);
            }

            a.expect(image.info(MINI_PNG)).toEqual({ width: 1, height: 1 });
            a.expect(() => image.info(new Uint8Array([1, 2, 3]))).toThrow(TypeError);

            const it = image.iterm2(MINI_PNG, { name: "dot.png", width: 2, height: "auto", stretch: false, noMove: true, terminator: "st" });
            a.expect(it.startsWith("\x1b]1337;File=")).toBe(true);
            a.expect(it.endsWith("\x1b\\")).toBe(true);
        });
    });

    c.fn("kitty", (t) => {
        t.it("encodes transmit, frame, place, remove, animate, compose, query, placeholders, and parseReply", (a) => {
            const rgb1x1 = new Uint8Array([255, 0, 128]);
            const tx = image.kitty.transmit(rgb1x1, {
                format: "rgb",
                width: 1,
                height: 1,
                id: 7,
                quiet: 1,
                compress: true,
                display: { placement: 1, columns: 2, rows: 1, z: 0, noMove: true },
            });
            a.expect(tx.startsWith("\x1b_G")).toBe(true);
            a.expect(tx).toContain("a=T");
            a.expect(tx).toContain("o=z");

            const fr = image.kitty.frame(rgb1x1, { format: "rgb", width: 1, height: 1, id: 7, gap: 50, overwrite: true });
            a.expect(fr).toContain("a=f");

            const pl = image.kitty.place({ id: 7, placement: 2, columns: 4, rows: 2, virtual: true });
            a.expect(pl).toContain("a=p");

            const rm = image.kitty.remove({ what: "i", id: 7, quiet: 1 });
            a.expect(rm).toContain("a=d");

            const an = image.kitty.animate({ id: 7, state: "loop", loops: 1, gap: 40 });
            a.expect(an).toContain("a=a");

            const cp = image.kitty.compose({ id: 7, from: 1, to: 2, x: 0, y: 0, width: 1, height: 1 });
            a.expect(cp).toContain("a=c");

            const q = image.kitty.query({ id: 9, format: "rgb" });
            a.expect(q).toContain("a=q");

            const ph = image.kitty.placeholders({ id: 7, placement: 2, columns: 2, rows: 1, indexed: true });
            a.expect(ph).toContain("\u{10EEEE}");

            const rep = image.kitty.parseReply("\x1b_Gi=7,p=2;OK\x1b\\");
            a.expect(rep).toMatchObject({ id: 7, placement: 2, ok: true, code: "", message: "OK" });
            a.expect(image.kitty.parseReply("not-a-reply")).toBeNull();
        });
    });
});

// ============================================================================
// prompt namespace (fuzzy, List, and async prompts validation/abort)
// ============================================================================
m.cls("prompt", (c) => {
    c.fn("fuzzy_and_List", (t) => {
        t.it("ranks fuzzy matches and drives prompt.List navigation, selection, and rendering", (a) => {
            const hits = prompt.fuzzy("abc", ["zzz", "a_b_c", "abc", "abx"], { limit: 10, positions: true });
            a.expect(hits.length).toBe(2);
            a.expect(hits[0].index).toBe(2);
            a.expect(hits[0].positions).toEqual([0, 1, 2]);

            const list = new prompt.List(["alpha", "beta", "gamma", "delta"], {
                hints: ["first", "second", "third", "fourth"],
                disabled: [1],
                multiple: true,
                wrap: true,
                minSelected: 1,
                maxSelected: 2,
            });
            a.expect(list.size).toBe(4);
            a.expect(list.matches).toBe(4);
            a.expect(list.current).toBe(0);
            a.expect(list.accept()).toBe("min");

            list.select(0, true);
            a.expect(list.selected).toBe(1);
            a.expect(list.accept()).toBeNull();
            a.expect(list.result()).toEqual([0]);

            list.command("down");
            // Index 1 is disabled so cursor skips to 2.
            a.expect(list.current).toBe(2);
            list.command("toggle");
            a.expect(list.result()).toEqual([0, 2]);
            list.goto(3);
            a.expect(list.current).toBe(3);

            const view = list.render(40, 4, { highlight: true, color: true });
            a.expect(view.lines.length).toBeGreaterThan(0);
            a.expect(view.total).toBe(4);
            a.expect(view.selected).toBe(2);

            a.expect(list.setQuery("gam")).toBe(1);
            a.expect(list.current).toBe(2);
            list.setQuery("");
            list.command("none");
            a.expect(list.selected).toBe(0);
        });
    });

    c.fn("async_prompts_abort_and_validation", (t) => {
        t.it("rejects immediately on pre-aborted AbortSignal and validates options synchronously", async (a) => {
            const ac = new AbortController();
            ac.abort(new Error("user-cancelled"));

            await a.rejects(() => prompt.text({ message: "Name?", signal: ac.signal, a11y: true }), /user-cancelled/);
            await a.rejects(() => prompt.password({ message: "Secret?", signal: ac.signal, a11y: true }), Error);
            await a.rejects(() => prompt.confirm({ message: "Proceed?", default: true, signal: ac.signal, a11y: true }), /user-cancelled/);
            await a.rejects(() => prompt.select({ message: "Pick", choices: ["a", "b"], signal: ac.signal, a11y: true }), /user-cancelled/);
            await a.rejects(() => prompt.multiselect({ message: "Pick many", choices: ["a", "b"], signal: ac.signal, a11y: true }), /user-cancelled/);
            await a.rejects(() => prompt.search({ message: "Find", choices: ["a", "b"], signal: ac.signal, a11y: true }), /user-cancelled/);
            await a.rejects(() => prompt.number({ message: "Count", min: 0, max: 10, integer: true, signal: ac.signal, a11y: true }), /user-cancelled/);

            a.expect(() => prompt.select({ message: "Empty", choices: [] })).toThrow(RangeError);
            a.expect(() => prompt.text({ message: "Bad", unknownKey: 1 })).toThrow(TypeError);
        });
    });
});

// ============================================================================
// format & a11y namespaces
// ============================================================================
m.cls("format", (c) => {
    c.fn("table_tree_wrap_box_markdown", (t) => {
        t.it("formats tables (array + VirtualRows), trees, wrapped text, boxes, and markdown", (a) => {
            const tbl = format.table(
                [
                    ["alice", 42],
                    ["bob", { text: 7, style: { bold: true } }],
                ],
                {
                    head: ["Name", "Score"],
                    align: ["left", "right"],
                    border: "rounded",
                    rowSeparators: true,
                    width: 40,
                    overflow: "truncate",
                    a11y: false,
                }
            );
            a.expect(tbl).toContain("alice");
            a.expect(tbl).toContain("42");

            const vtbl = format.table(
                { count: 5, row: (i) => [`row-${i}`, i * 10] },
                { head: ["Item", "Val"], offset: 1, limit: 2, border: "ascii", a11y: false }
            );
            a.expect(vtbl).toContain("row-1");
            a.expect(vtbl).toContain("row-2");
            a.expect(vtbl).not.toContain("row-0");

            const tr = format.tree(
                { label: "root", children: ["child1", { label: "child2", children: ["leaf"] }] },
                { guides: "rounded", width: 40, maxDepth: 8, a11y: false }
            );
            a.expect(tr).toContain("root");
            a.expect(tr).toContain("leaf");

            const wrapped = format.wrap("alpha beta gamma delta epsilon", 12, {
                align: "justify",
                algorithm: "optimal",
                hard: true,
                indent: 2,
                hangingIndent: 0,
            });
            a.expect(wrapped.length).toBeGreaterThan(1);
            a.expect(wrapped[0].startsWith("  ")).toBe(true);

            const boxed = format.box("hello box", { title: "Info", width: 20, padding: 1, border: "double", align: "center", a11y: false });
            a.expect(boxed).toContain("Info");
            a.expect(boxed).toContain("hello box");

            const md = format.markdown("# Title\n\nSome **bold** and [link](https://example.com).\n", {
                width: 60,
                links: true,
                ascii: false,
                a11y: false,
            });
            a.expect(md).toContain("Title");
            a.expect(md).toContain("bold");
        });
    });

    c.fn("ProgressBar_Spinner_StatusLine", (t) => {
        t.it("drives ProgressBar, Spinner, and StatusLine deterministically with a fake clock", (a) => {
            let nowMs = 0;
            const clock = () => nowMs;
            const out = [];
            const write = (s) => {
                out.push(s);
                return s.length;
            };

            const bar = new format.ProgressBar({ total: 10, label: "DL", width: 10, unicode: true, clock, write, a11y: false });
            a.expect(bar.update(5)).toBeGreaterThan(0);
            nowMs = 1000;
            a.expect(bar.update(10)).toBeGreaterThan(0);
            bar.done();
            a.expect(() => bar.update(11)).toThrow(RangeError);

            const sp = new format.Spinner({ text: "Working", clock, a11y: false });
            const s0 = sp.start();
            const s1 = sp.tick();
            const s2 = sp.stop("Done");
            a.expect(s0.length).toBeGreaterThan(0);
            a.expect(s1.length).toBeGreaterThan(0);
            a.expect(s2).toContain("Done");

            const sl = new format.StatusLine({ width: 30, clock, a11y: false });
            a.expect(sl.set("step 1").length).toBeGreaterThan(0);
            // Unchanged text returns "".
            a.expect(sl.set("step 1")).toBe("");
            a.expect(sl.done("finished")).toContain("finished");
        });
    });
});

m.cls("a11y", (c) => {
    c.fn("enabled_set_color_settings", (t) => {
        t.it("overrides a11y mode, inspects settings, and restores default cleanly", (a) => {
            try {
                a11y.set(true);
                a.expect(a11y.enabled()).toBe(true);
                const sOn = a11y.settings();
                a.expect(sOn.enabled).toBe(true);
                a.expect(sOn.source).toBe("option");
                a.expect(sOn.animation).toBe(false);
                a.expect(sOn.boxDrawing).toBe(false);
                a.expect(sOn.numberedChoices).toBe(true);
                a.expect(typeof a11y.color()).toBe("boolean");

                a11y.set(false);
                a.expect(a11y.enabled()).toBe(false);
                a.expect(a11y.settings().source).toBe("option");
            } finally {
                a11y.set(null);
            }
        });
    });
});

// ============================================================================
// Top-level TUI classes: Style, Layout, TableView, ListView, TextBuffer, Surface, Screen, App
// ============================================================================
m.cls("TUI", (c) => {
    c.fn("Style_Layout_Views_TextBuffer_Surface_Screen", (t) => {
        t.it("renders Layout, TableView, ListView, TextBuffer, Editor, progress, spinner onto Surface and Screen", (a) => {
            const st = new Style({ fg: "#88ccff" });
            const stBold = st.with({ bold: true });

            const compiled = new Layout({
                id: "root",
                direction: "column",
                children: [
                    { id: "top", height: 5 },
                    { id: "bottom", height: { fill: 1 } },
                ],
            });
            a.expect(compiled.update(40, 14)).toBe(true);
            // Second update with same size returns false (zero re-solve).
            a.expect(compiled.update(40, 14)).toBe(false);
            const topRect = compiled.rect("top");
            const botInner = compiled.inner("bottom");
            a.expect(topRect).toEqual({ x: 0, y: 0, width: 40, height: 5 });
            a.expect(botInner.height).toBe(9);

            const tv = new TableView({
                columns: [
                    { key: "name", title: "Name", width: 12, align: "left", style: st },
                    { key: "pct", title: "Pct", width: 10, align: "right", progress: true },
                ],
                head: stBold,
                selected: stBold,
            });
            tv.move(1, 3);
            a.expect(tv.selected).toBe(1);

            const lv = new ListView({ selected: stBold, match: st, multiple: false });
            const items = ["apple", "apricot", "banana"];
            a.expect(lv.filter(items, "ap")).toBe(2);
            lv.move(1);
            a.expect(lv.selected).toBe(1);

            const tb = new TextBuffer({ maxLines: 100, maxBytes: 8192, wrap: "word", markdown: false });
            const ed = new lineedit.Editor();
            const surf = new Surface(40, 14, { ambiguousWide: false, linear: false });
            const scr = new Screen(40, 14);
            try {
                tb.append("line one\nline two match\n", st);
                a.expect(tb.lines).toBeGreaterThanOrEqual(2);
                a.expect(tb.filter("match", stBold)).toBe(1);
                tb.filter("");
                tb.scrollBy(0);
                tb.follow = true;
                a.expect(tb.follow).toBe(true);

                ed.insert("query");

                surf.clear(null);
                surf.fill({ x: 0, y: 0, width: 40, height: 1 }, " ", st);
                a.expect(surf.text(0, 0, "Header", stBold)).toBe(6);
                surf.box({ x: 0, y: 1, width: 20, height: 4 }, "Box", st);
                a.expect(surf.paragraph({ x: 1, y: 2, width: 18, height: 2 }, "hello wrapped paragraph", st, 0)).toBeGreaterThanOrEqual(1);
                surf.table({ x: 20, y: 1, width: 20, height: 4 }, [{ name: "a", pct: 0.5 }, { name: "b", pct: 1 }], tv);
                surf.list({ x: 0, y: 5, width: 20, height: 4 }, items, lv);
                surf.view({ x: 20, y: 5, width: 20, height: 4 }, tb);
                surf.input({ x: 0, y: 10, width: 20, height: 1 }, ed, "> ", st);
                surf.progress({ x: 0, y: 11, width: 20, height: 1 }, 0.5, st);
                surf.spinner(0, 12, 1, st);
                surf.cursor(2, 10);

                const renderedStr = surf.toString({ profile: { depth: 24 }, trimEnd: true });
                a.expect(renderedStr).toContain("Header");
                a.expect(renderedStr).toContain("Box");

                const diff = scr.render(surf);
                a.expect(diff.length).toBeGreaterThan(0);

                surf.resize(20, 8);
                a.expect(surf.width).toBe(20);
                a.expect(surf.height).toBe(8);

                tb.clear();
                a.expect(tb.lines).toBe(0);
            } finally {
                scr.close();
                surf.close();
                ed.close();
                tb.close();
            }
            a.expect(surf.closed).toBe(true);
            a.expect(tb.closed).toBe(true);
            verify.prototypeIntegrity(a, () => {
                const s = new Surface(4, 2);
                s.close();
            });
        });
    });

    c.fn("App", (t) => {
        t.it("runs a linear a11y App loop, calls draw/invalidate/exit, and disposes cleanly", async (a) => {
            let drawCalls = 0;
            const app = new App(
                {
                    draw(s, frame) {
                        drawCalls++;
                        a.expect(frame.mode).toBe("linear");
                        a.expect(frame.app).toBe(app);
                        s.text(0, 0, "hello app", null);
                        if (drawCalls === 1) {
                            app.invalidate();
                            app.exit("app-result");
                        }
                    },
                    event() {},
                },
                { altScreen: false, mouse: false, paste: false, fps: 30, a11y: true }
            );
            try {
                const res = await app.run();
                a.expect(res).toBe("app-result");
                a.expect(drawCalls).toBeGreaterThanOrEqual(1);
            } finally {
                await app[Symbol.asyncDispose]();
            }

            a.expect(() => new App(null)).toThrow(TypeError);
            a.expect(() => new App({ draw() {} }, { bogus: 1 })).toThrow(TypeError);
        });
    });
});

m.run();
