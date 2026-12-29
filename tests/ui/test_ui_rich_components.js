// covers: dyna:ui.Context
import * as ui from "dyna:ui";

let pass = 0, fail = 0;
function ok(c, m) { if (c) pass++; else { fail++; print("FAIL: " + m); } }
function throws(fn, pat, m) {
    let err = null;
    try { fn(); } catch (e) { err = e; }
    ok(err !== null && (!pat || pat.test(String(err))), `${m}${err ? ` (got: ${err})` : " (did not throw)"}`);
}
function pxAt(buf, w, x, y) {
    const o = (y * w + x) * 4;
    return [buf[o], buf[o + 1], buf[o + 2], buf[o + 3]];
}
function countNonBg(buf, bg) {
    let n = 0;
    for (let i = 0; i < buf.length; i += 4)
        if (buf[i] !== bg[0] || buf[i + 1] !== bg[1] || buf[i + 2] !== bg[2]) n++;
    return n;
}

// 1. Theme semantic colors & shadow option
{
    const c = new ui.Context({ width: 200, height: 120, clock: "manual" });
    ok(typeof ui.themes.dark.success === "number" && ui.themes.dark.success > 0, "themes.dark.success exists");
    ok(typeof ui.themes.dark.warning === "number" && ui.themes.dark.warning > 0, "themes.dark.warning exists");
    ok(typeof ui.themes.dark.info === "number" && ui.themes.dark.info > 0, "themes.dark.info exists");
    ok(typeof ui.themes.light.success === "number" && ui.themes.light.success > 0, "themes.light.success exists");
    c.theme({ success: 0x11aa22ff, warning: 0xdd9900ff, info: 0x2288eeff });
    const t = c.theme();
    ok(t.success === 0x11aa22ff && t.warning === 0xdd9900ff && t.info === 0x2288eeff, "theme semantic colors round-trip");

    // Box shadow draws pixels outside box bounds
    c.frame((u) => {
        u.column({ padding: 30 }, (u) => {
            u.box({ width: 60, height: 30, fill: 0xffffffff, radius: 6, shadow: 12 }, () => {});
        });
    });
    const withShadow = new Uint8Array(c.pixels());
    c.frame((u) => {
        u.column({ padding: 30 }, (u) => {
            u.box({ width: 60, height: 30, fill: 0xffffffff, radius: 6, shadow: 0 }, () => {});
        });
    });
    const noShadow = c.pixels();
    let shadowDiff = 0;
    for (let i = 0; i < withShadow.length; i += 4)
        if (withShadow[i] !== noShadow[i] || withShadow[i + 1] !== noShadow[i + 1] || withShadow[i + 2] !== noShadow[i + 2]) shadowDiff++;
    ok(shadowDiff > 100, `box shadow darkens surrounding pixels (${shadowDiff} px)`);
    c.close();
}

// 2. Grid layout (fixed columns & responsive minWidth)
{
    const c = new ui.Context({ width: 620, height: 300, clock: "manual" });
    let r0, r1, r2, r3;
    const drawFixed = (u) => {
        u.grid({ columns: 3, colGap: 10, rowGap: 20, padding: 10, id: "g1" }, (u) => {
            u.box({ id: "c0", height: 40, fill: 0x334455ff }, () => {}); r0 = u.lastRect();
            u.box({ id: "c1", height: 40, fill: 0x334455ff }, () => {}); r1 = u.lastRect();
            u.box({ id: "c2", height: 40, fill: 0x334455ff }, () => {}); r2 = u.lastRect();
            u.box({ id: "c3", height: 40, fill: 0x334455ff }, () => {}); r3 = u.lastRect();
        });
    };
    c.frame(drawFixed);
    c.frame(drawFixed);
    ok(r0 && r1 && r2 && r3, "grid cell rects resolved");
    ok(Math.abs(r0.width - r1.width) <= 1 && Math.abs(r1.width - r2.width) <= 1, "grid columns equal width");
    ok(r0.y === r1.y && r1.y === r2.y, "grid row 0 cells share y");
    ok(r3.x === r0.x, "grid row 1 col 0 aligns with row 0 col 0");
    ok(Math.abs((r3.y - (r0.y + r0.height)) - 20) <= 1, `grid rowGap honored (${r3.y - (r0.y + r0.height)})`);
    ok(Math.abs((r1.x - (r0.x + r0.width)) - 10) <= 1, `grid colGap honored (${r1.x - (r0.x + r0.width)})`);

    // Responsive auto-fit columns
    let a0, a1, a2;
    const drawAuto = (u) => {
        u.grid({ columns: { minWidth: 180 }, gap: 10, id: "gauto" }, (u) => {
            u.box({ id: "a0", height: 30, fill: 0x334455ff }, () => {}); a0 = u.lastRect();
            u.box({ id: "a1", height: 30, fill: 0x334455ff }, () => {}); a1 = u.lastRect();
            u.box({ id: "a2", height: 30, fill: 0x334455ff }, () => {}); a2 = u.lastRect();
        });
    };
    c.frame(drawAuto);
    c.frame(drawAuto);
    ok(a0.y === a1.y && a1.y === a2.y, "auto-grid fits 3 cols at 620px width");
    c.resize(400, 300);
    c.frame(drawAuto);
    c.frame(drawAuto);
    ok(a0.y === a1.y && a2.y > a0.y, "auto-grid wraps to 2 cols at 400px width");
    c.resize(200, 300);
    c.frame(drawAuto);
    c.frame(drawAuto);
    ok(a1.y > a0.y && a2.y > a1.y, "auto-grid collapses to 1 col at 200px width");
    c.close();
}

// 3. Alert banner (kinds + closable click)
{
    const c = new ui.Context({ width: 320, height: 120, clock: "manual" });
    let open = true, ar = null;
    const scene = (u) => {
        if (open) {
            open = u.alert("Deploy Ready", "All checks green", { kind: "success", closable: true });
            ar = u.lastRect();
        }
    };
    c.frame(scene);
    c.frame(scene);
    ok(open === true, "alert stays open initially");
    ok(ar && ar.width > 100 && ar.height > 20, "alert has non-empty rect");
    // Close button is at top-right inside alert
    const cx = ar.x + ar.width - 14, cy = ar.y + 14;
    c.pointer({ x: cx, y: cy, buttons: 1 });
    c.frame(scene);
    c.pointer({ x: cx, y: cy, buttons: 0 });
    c.frame(scene);
    ok(open === false, "clicking alert close button returns false");

    // Distinct rendering between info and error
    c.frame((u) => u.alert("A", "B", { kind: "info" }));
    const pInfo = new Uint8Array(c.pixels());
    c.frame((u) => u.alert("A", "B", { kind: "error" }));
    const pErr = c.pixels();
    let diff = 0;
    for (let i = 0; i < pInfo.length; i++) if (pInfo[i] !== pErr[i]) diff++;
    ok(diff > 100, "alert kinds render distinct semantic colors");
    c.close();
}

// 4. Stat card + Chart (line/area/bar/scatter + large Float64Array + hover + hostile proxy)
{
    const c = new ui.Context({ width: 520, height: 340, clock: "manual" });
    const big = new Float64Array(50000);
    for (let i = 0; i < big.length; i++) big[i] = Math.sin(i * 0.002) * 50 + 50;
    const f32 = new Float32Array([10, 40, 25, 80, 60]);

    c.frame((u) => {
        u.stat("Throughput", "48.9k", { delta: "+12%", trend: "up", sparkline: f32, shadow: 4 });
        u.chart("Metrics", [
            { name: "Primary", values: big, color: 0x3d7effff },
            { name: "Secondary", values: [20, 45, 35, 70, 55] },
        ], { type: "line", height: 140, grid: true, legend: true, axes: true, hover: true });
    });
    const st = c.stats();
    ok(st.vertices < 30000, `50k-point chart decimated cleanly (${st.vertices} verts)`);

    for (const type of ["line", "area", "bar", "scatter"]) {
        c.frame((u) => {
            u.chart("C_" + type, [
                { name: "s1", values: [10, 30, 20, 50, 40] },
                { name: "s2", values: [15, 25, 35, 30, 45] },
            ], { type, height: 120 });
        });
        c.frame((u) => {
            u.chart("C_" + type, [
                { name: "s1", values: [10, 30, 20, 50, 40] },
                { name: "s2", values: [15, 25, 35, 30, 45] },
            ], { type, height: 120 });
        });
        const bg = [32, 36, 40];
        ok(countNonBg(c.pixels(), bg) > 200, `chart type="${type}" renders pixels`);
    }

    // Hover crosshair inside chart
    c.pointer({ x: 240, y: 80, buttons: 0 });
    c.frame((u) => {
        u.chart("C_hover", [{ name: "cpu", values: [10, 50, 90, 40] }], { type: "area", height: 120, hover: true });
    });
    const stHover = c.stats();
    ok(stHover.elements > 10, "chart hover renders readout");

    // Hostile getter attempting to detach earlier series TypedArray buffer
    const ab = new ArrayBuffer(32);
    const f64 = new Float64Array(ab);
    f64.set([1, 2, 3, 4]);
    const hostileSeries = [
        { name: "s0", values: f64 },
        new Proxy({ name: "s1", values: [1, 2] }, {
            get(target, prop) {
                if (prop === "values" && ab.byteLength > 0) structuredClone(ab, { transfer: [ab] });
                return target[prop];
            },
        }),
    ];
    throws(() => {
        c.frame((u) => u.chart("hostile", hostileSeries));
    }, /detached|TypeError/, "hostile proxy detaching earlier Float64Array is safely caught");
    c.close();
}

// 5. Gauge (thresholds + keyboard & drag interaction)
{
    const c = new ui.Context({ width: 220, height: 220, clock: "manual" });
    let val = 40, gr = null;
    const draw = (u) => {
        val = u.gauge("CPU", val, 0, 100, { unit: "%", size: 120, warning: 70, error: 90, interactive: true });
        gr = u.lastRect();
    };
    c.frame(draw);
    const pLow = new Uint8Array(c.pixels());
    val = 95;
    c.frame(draw);
    const pErr = new Uint8Array(c.pixels());
    let gdiff = 0;
    for (let i = 0; i < pLow.length; i++) if (pLow[i] !== pErr[i]) gdiff++;
    ok(gdiff > 200, "gauge shifts rendering across thresholds");

    // Drag up increases value
    val = 50;
    c.frame(draw);
    c.frame(draw);
    const cx = gr.x + gr.width / 2, cy = gr.y + gr.height / 2;
    c.pointer({ x: cx, y: cy, buttons: 1 });
    c.frame(draw);
    c.pointer({ x: cx, y: cy - 30, buttons: 1 });
    c.frame(draw);
    c.pointer({ x: cx, y: cy - 30, buttons: 0 });
    c.frame(draw);
    ok(val > 65 && val <= 100, `interactive gauge vertical drag raised value (${val.toFixed(1)})`);

    // Keyboard Up arrow increases focused gauge
    const prev = val;
    c.key("up", true);
    c.frame(draw);
    c.key("up", false);
    ok(val > prev, `focused gauge Up arrow increased value (${prev.toFixed(1)} -> ${val.toFixed(1)})`);
    c.close();
}

// 6. ColorPicker (swatch click + alpha)
{
    const c = new ui.Context({ width: 300, height: 360, clock: "manual" });
    const swatches = [0xff0000ff, 0x00ff00ff, 0x0000ffff];
    let col = 0xff0000ff, cr = null;
    const draw = (u) => {
        col = u.colorPicker("Accent", col, { alpha: true, swatches, width: 220 });
        cr = u.lastRect();
    };
    c.frame(draw);
    c.frame(draw);
    ok(col === 0xff0000ff, "colorPicker unchanged returns same color");
    ok(cr && cr.width >= 218 && cr.height > 150, `colorPicker laid out (${cr?.width}x${cr?.height})`);
    // Click second swatch (green): bottom row, second 18x18 box (x ~ cr.x + 18 + 4 + 9)
    const sx = cr.x + 30, sy = cr.y + cr.height - 9;
    c.pointer({ x: sx, y: sy, buttons: 1 });
    c.frame(draw);
    c.pointer({ x: sx, y: sy, buttons: 0 });
    c.frame(draw);
    ok(col === 0x00ff00ff, `colorPicker swatch click changed color (0x${col.toString(16)})`);
    c.close();
}

// 7. MultiSelect (referential identity when unchanged, toggle, All/Clear, search)
{
    const c = new ui.Context({ width: 320, height: 320, clock: "manual" });
    const opts = ["Alpha", "Beta", "Gamma", "Delta"];
    let sel = [1], mr = null;
    const draw = (u) => {
        sel = u.multiSelect("Roles", opts, sel, { placeholder: "Pick...", search: true, width: 180, help: "Choose one or more" });
        mr = u.lastRect();
    };
    const orig = sel;
    c.frame(draw);
    c.frame(draw);
    ok(sel === orig, "multiSelect returns identical array reference when unchanged");

    // Click trigger to open popup
    c.pointer({ x: mr.x + 20, y: mr.y + mr.height / 2, buttons: 1 });
    c.frame(draw);
    c.pointer({ x: mr.x + 20, y: mr.y + mr.height / 2, buttons: 0 });
    c.frame(draw);
    const r0 = c.lastRect(0);
    ok(r0 !== null, "multiSelect popup exposes item lastRect(0)");
    // Click item 0 ("Alpha") to toggle on
    c.pointer({ x: r0.x + 20, y: r0.y + r0.height / 2, buttons: 1 });
    c.frame(draw);
    c.pointer({ x: r0.x + 20, y: r0.y + r0.height / 2, buttons: 0 });
    c.frame(draw);
    ok(sel !== orig && sel.length === 2 && sel[0] === 0 && sel[1] === 1, `multiSelect toggled item 0 -> [${sel}]`);
    c.close();
}

// 8. CommandPalette (open, fuzzy filter, Up/Down, Return, Escape)
{
    const c = new ui.Context({ width: 640, height: 420, clock: "manual" });
    const cmds = [
        { label: "Open File", subtitle: "Quick open", shortcut: "Ctrl+P", category: "File" },
        { label: "Build Project", subtitle: "Compile workspace", shortcut: "Ctrl+B", category: "Build" },
        "Toggle Theme",
    ];
    let trigger = false, picked = -1;
    const draw = (u) => {
        if (trigger) { u.openCommandPalette("cp"); trigger = false; }
        picked = u.commandPalette("cp", cmds, { placeholder: "Search commands..." });
    };
    c.frame(draw);
    ok(picked === -1, "closed commandPalette returns -1");

    trigger = true;
    c.frame(draw);
    c.frame(draw);
    // Fuzzy type "bld" -> matches "Build Project" (index 1)
    c.type("bld");
    c.frame(draw);
    c.key("return", true);
    c.frame(draw);
    c.key("return", false);
    ok(picked === 1, `commandPalette fuzzy search + Return picked index 1 (got ${picked})`);

    // Reopen and Escape closes cleanly
    trigger = true;
    c.frame(draw);
    c.frame(draw);
    c.key("escape", true);
    c.frame(draw);
    c.key("escape", false);
    ok(picked === -1, "commandPalette Escape closes without picking");
    c.close();
}

// 9. Popover (anchor placements + Escape close)
{
    const c = new ui.Context({ width: 400, height: 300, clock: "manual" });
    let wantOpen = false, isOpen = false;
    const draw = (u) => {
        u.column({ padding: 80 }, (u) => {
            u.button("Info");
            if (wantOpen) { u.openPopover("p1"); wantOpen = false; }
            isOpen = u.popover("p1", { placement: "right", width: 140 }, (u) => {
                u.label("Anchored note");
            });
        });
    };
    c.frame(draw);
    ok(isOpen === false, "popover closed initially");
    wantOpen = true;
    c.frame(draw);
    c.frame(draw);
    ok(isOpen === true, "openPopover opens popover");
    c.key("escape", true);
    c.frame(draw);
    c.key("escape", false);
    c.frame(draw);
    ok(isOpen === false, "Escape closes popover");
    c.close();
}

// 10. CodeView (virtualization + selection + keyboard navigation)
{
    const c = new ui.Context({ width: 480, height: 300, clock: "manual" });
    const lines = Array.from({ length: 5000 }, (_, i) => `const line_${i} = ${i} * 2;`).join("\n");
    let sel = -1;
    const draw = (u) => {
        sel = u.codeView("src", lines, { rows: 10, lineNumbers: true, highlightLine: 2, selectedLine: sel });
    };
    c.frame(draw);
    c.frame(draw);
    const st = c.stats();
    ok(st.elements < 120, `5000-line codeView virtualizes elements (${st.elements})`);
    const lr = c.lastRect(3);
    ok(lr !== null, "codeView exposes visible line lastRect(3)");
    c.pointer({ x: lr.x + 40, y: lr.y + lr.height / 2, buttons: 1 });
    c.frame(draw);
    c.pointer({ x: lr.x + 40, y: lr.y + lr.height / 2, buttons: 0 });
    c.frame(draw);
    ok(sel === 3, `clicking codeView line 3 selects it (got ${sel})`);
    c.key("down", true);
    c.frame(draw);
    c.key("down", false);
    ok(sel === 4, `Down arrow moves codeView selection to 4 (got ${sel})`);
    c.close();
}

// 11. Canvas + DrawSurface (primitives, scale, detached safety, exception recovery)
{
    const c = new ui.Context({ width: 240, height: 160, scale: 2, clock: "manual" });
    let leaked = null, sw = 0, sh = 0;
    c.frame((u) => {
        u.canvas("cv", { width: 120, height: 80, fill: 0x101214ff, border: 0x50565eff, radius: 4 }, (g) => {
            leaked = g;
            sw = g.width;
            sh = g.height;
            g.rect(4, 4, 24, 16, 0x3d7effff, 3);
            g.strokeRect(32, 4, 24, 16, 0x2ea043ff, 2, 2);
            g.circle(74, 14, 8, 0xd29922ff);
            g.strokeCircle(96, 14, 8, 0xf85149ff, 2);
            g.arc(20, 52, 12, 0, Math.PI, 0xa371f7ff, 2.5);
            g.line(40, 44, 70, 64, 0xffffffff, 2);
            g.polyline([[75, 44], [90, 64], [110, 44]], 0x2dd4bfff, 2);
            g.polygon([[4, 30], [16, 30], [10, 42]], 0xf472b6ff);
            g.text(44, 24, "OK", 0xffffffff, 12);
        });
        throws(() => leaked.rect(0, 0, 10, 10, 0xffffffff), /DrawSurface/, "detached DrawSurface.rect throws inside same frame");
        throws(() => leaked.width, /DrawSurface/, "detached DrawSurface.width throws inside same frame");
    });
    ok(sw === 120 && sh === 80, `DrawSurface reports logical dimensions at 2x scale (${sw}x${sh})`);
    ok(countNonBg(c.pixels(), [32, 36, 40]) > 500, "canvas primitives rendered pixels");
    throws(() => leaked.circle(10, 10, 5, 0xffffffff), /DrawSurface/, "detached DrawSurface throws after frame");

    // Exception inside canvas callback still detaches surface and keeps Context healthy
    let leakedErr = null;
    throws(() => {
        c.frame((u) => {
            u.canvas("cvErr", { width: 80, height: 40 }, (g) => {
                leakedErr = g;
                throw new Error("boom");
            });
        });
    }, /boom/, "exception inside canvas callback propagates");
    throws(() => leakedErr.line(0, 0, 10, 10, 0xffffffff), /DrawSurface/, "DrawSurface detached even after callback threw");
    ok(c.frame((u) => u.label("recovered")) === true, "Context recovers cleanly after canvas callback throws");

    // Async canvas callback rejected
    throws(() => {
        c.frame((u) => {
            u.canvas("cvAsync", async () => {});
        });
    }, /synchronous/, "async canvas callback rejected");
    c.close();
}

// 12. Enhanced existing widgets (rounded image, combo width, card subtitle/height, Space key)
{
    const c = new ui.Context({ width: 320, height: 220, clock: "manual" });
    const imgData = new Uint8Array(32 * 32 * 4);
    for (let i = 0; i < imgData.length; i += 4) { imgData[i] = 250; imgData[i + 1] = 40; imgData[i + 2] = 40; imgData[i + 3] = 255; }
    const h = c.addImage(imgData, 32, 32);
    c.frame((u) => {
        u.column({ padding: 10, gap: 8 }, (u) => {
            u.image(h, 32, 32, 0xffffffff, 16);
            u.combo("Role", ["Viewer", "Maintainer", "Owner"], 1, { width: 200 });
            u.card("Details", { width: 260, height: "grow", subtitle: "Updated 2m ago" }, (u) => {
                u.label("Body");
            });
        });
    });
    const pix = c.pixels();
    // Top-left corner of circular image at (10, 10) should be bg (not red 250), center at (26, 26) should be red (250)
    const corner = pxAt(pix, 320, 10, 10);
    const center = pxAt(pix, 320, 26, 26);
    ok(corner[0] < 100 && center[0] > 200, `rounded image clips corners (corner=${corner[0]}, center=${center[0]})`);

    // Space key activates focused button
    let clicked = false;
    const drawBtn = (u) => { if (u.button("Go")) clicked = true; };
    c.frame(drawBtn);
    c.frame(drawBtn);
    c.key("tab", true); c.frame(drawBtn); c.key("tab", false);
    c.key("space", true); c.frame(drawBtn); c.key("space", false);
    ok(clicked === true, "key('space', true) activates focused button");
    c.close();
}

// 13. Strict option bags & NUL-key rejection on all new methods
{
    const c = new ui.Context({ width: 200, height: 200, clock: "manual" });
    c.frame((u) => {
        throws(() => u.grid({ bogus: 1 }, () => {}), /unknown option/, "grid rejects unknown option");
        throws(() => u.grid({ ["width\0q"]: 1 }, () => {}), /unknown option/, "grid rejects NUL option key");
        throws(() => u.grid({ columns: 0 }, () => {}), /RangeError/, "grid rejects columns: 0");
        throws(() => u.alert("a", "b", { kind: "nope" }), /TypeError/, "alert rejects invalid kind");
        throws(() => u.alert("a", "b", { extra: 1 }), /unknown option/, "alert rejects unknown option");
        throws(() => u.stat("a", "1", { trend: "sideways" }), /TypeError/, "stat rejects invalid trend");
        throws(() => u.chart("c", []), /RangeError/, "chart rejects empty series");
        throws(() => u.chart("c", [{ name: "a", values: [1], bogus: 1 }]), /unknown option/, "chart rejects unknown series option");
        throws(() => u.gauge("g", 5, 10, 10), /RangeError/, "gauge rejects min >= max");
        throws(() => u.colorPicker("p", 0xffffffff, { swatches: [] }), /TypeError/, "colorPicker rejects empty swatches");
        throws(() => u.multiSelect("m", ["a"], [1.5]), /RangeError/, "multiSelect rejects non-integer index");
        throws(() => u.commandPalette("cp", [{ label: "a", bad: 1 }]), /unknown option/, "commandPalette rejects unknown item option");
        throws(() => u.popover("pv", { placement: "center" }, () => {}), /TypeError/, "popover rejects invalid placement");
        throws(() => u.codeView("cv", "a", { rows: 0 }), /RangeError/, "codeView rejects rows: 0");
        throws(() => u.canvas("cn", { bogus: 1 }, () => {}), /unknown option/, "canvas rejects unknown option");
    });
    c.close();
}

// 14. Regression tests for review findings (C1-C11, I1-I15)
{
    // C1: Hostile getter calling close() outside frame() must not UAF
    const c1 = new ui.Context({ width: 200, height: 200, clock: "manual" });
    throws(() => {
        c1.row({ get width() { c1.close(); return 10; }, height: 20 }, () => {});
    }, /frame\(\)|closed|TypeError/, "C1: row() outside frame() rejects before running option getters");
    c1.close();

    // C8: Empty strings on a fresh Context (no memcpy/memcmp NULL UB)
    const c8 = new ui.Context({ width: 200, height: 100, clock: "manual" });
    ok(c8.frame((u) => { u.label(""); u.label(""); }) === true, "C8: empty labels on fresh Context succeed cleanly");
    c8.close();

    // C2 + C3: >400 distinct glyphs (triggers glyph table grow during ui_run_get) + >20 ellipsized texts
    const c23 = new ui.Context({ width: 220, height: 400, clock: "manual" });
    for (let sz = 10; sz <= 26; sz += 2) {
        c23.theme({ fontSize: sz });
        c23.frame((u) => {
            u.column({ width: 80 }, (u) => {
                for (let k = 0; k < 20; k++) {
                    u.button(`LongEllipsizedLabel_${sz}_${k}_ABCDEFGHIJKLMNOPQRSTUVWXYZ`);
                }
            });
        });
    }
    ok(c23.stats().glyphs >= 384, `C2/C3: glyph cache grew past 384 cleanly (${c23.stats().glyphs} glyphs)`);
    c23.close();

    // C4: Popover anchors stably to trigger across frames 1-4 and closed popover preserves lastRect()
    const c4 = new ui.Context({ width: 500, height: 300, clock: "manual" });
    let trigRect = null, popRect1 = null, popRect3 = null, wantPop = false;
    const drawPop = (u) => {
        u.column({ padding: 40 }, (u) => {
            u.button("AnchorBtn");
            if (wantPop) { u.openPopover("p_anchor"); wantPop = false; }
            const open = u.popover("p_anchor", { placement: "right", width: 120 }, (u) => {
                u.label("Popover body");
            });
            if (!open) trigRect = u.lastRect();
            else popRect1 = u.lastRect();
        });
    };
    c4.frame(drawPop);
    c4.frame(drawPop);
    ok(trigRect && trigRect.x === 48 && trigRect.y === 48, `C4: closed popover preserves trigger lastRect (${trigRect?.x},${trigRect?.y})`);
    wantPop = true;
    c4.frame(drawPop);
    c4.frame(drawPop);
    const snap1 = popRect1 ? { x: popRect1.x, y: popRect1.y } : null;
    c4.frame(drawPop);
    c4.frame(drawPop);
    popRect3 = popRect1 ? { x: popRect1.x, y: popRect1.y } : null;
    ok(snap1 && popRect3 && snap1.x === popRect3.x && snap1.y === popRect3.y, `C4: popover stays anchored without drifting (${snap1?.x},${snap1?.y} vs ${popRect3?.x},${popRect3?.y})`);
    ok(snap1 && snap1.x >= trigRect.x + trigRect.width, `C4: right popover sits to right of trigger (${snap1?.x} >= ${trigRect.x + trigRect.width})`);
    c4.close();

    // C7: High-scale / huge-size font clamping in stat, gauge, canvas.text
    const c7 = new ui.Context({ width: 300, height: 300, scale: 2, clock: "manual" });
    c7.theme({ fontSize: 200 });
    ok(c7.frame((u) => {
        u.stat("Big", "99");
        u.gauge("BigG", 50, 0, 100, { size: 1600 });
        u.canvas("BigC", { width: 100, height: 100 }, (g) => {
            g.text(0, 0, "Hi", 0xffffffff, 400);
        });
    }) === true, "C7: stat/gauge/canvas.text clamp device font px <= 512 without error");
    c7.close();

    // C11 + I1: 12 distinct-hue colorPickers do not overwrite user images; image handle reuse invalidates ui_same_input
    const c11 = new ui.Context({ width: 400, height: 400, clock: "manual" });
    const red32 = new Uint8Array(32 * 32 * 4);
    for (let i = 0; i < red32.length; i += 4) { red32[i] = 255; red32[i + 3] = 255; }
    const userImg = c11.addImage(red32, 32, 32);
    const hues = [0xff0000ff, 0xff4400ff, 0xff8800ff, 0xffcc00ff, 0x88ff00ff, 0x00ff00ff, 0x00ff88ff, 0x00ffffff, 0x0088ffff, 0x0000ffff, 0x8800ffff, 0xff00ffff];
    c11.frame((u) => {
        for (let k = 0; k < hues.length; k++) u.colorPicker("cp" + k, hues[k], { width: 100 });
        u.image(userImg);
    });
    c11.removeImage(userImg);
    const green64 = new Uint8Array(64 * 20 * 4);
    for (let i = 0; i < green64.length; i += 4) { green64[i + 1] = 255; green64[i + 3] = 255; }
    const userImg2 = c11.addImage(green64, 64, 20);
    let imgR = null;
    const drawImg = (u) => { u.image(userImg2); imgR = u.lastRect(); };
    c11.frame(drawImg);
    c11.frame(drawImg);
    ok(imgR && imgR.width === 64 && imgR.height === 20, `C11/I1: reused image handle updates layout (${imgR?.width}x${imgR?.height})`);
    c11.close();

    // I5 + I10: gauge with warning: undefined / error: undefined and NaN value
    const ci5 = new ui.Context({ width: 200, height: 200, clock: "manual" });
    ci5.frame((u) => u.gauge("G1", 50, 0, 100, { size: 100 }));
    const pBase = new Uint8Array(ci5.pixels());
    ci5.frame((u) => u.gauge("G1", 50, 0, 100, { size: 100, warning: undefined, error: undefined }));
    const pUndef = ci5.pixels();
    let udiff = 0;
    for (let i = 0; i < pBase.length; i++) if (pBase[i] !== pUndef[i]) udiff++;
    ok(udiff === 0, "I5: gauge({ warning: undefined, error: undefined }) matches default color");

    let gnan = NaN;
    const drawNan = (u) => { gnan = u.gauge("GN", gnan, 0, 100, { interactive: true }); };
    ci5.frame(drawNan);
    ci5.frame(drawNan);
    ci5.key("tab", true); ci5.frame(drawNan); ci5.key("tab", false);
    ci5.key("up", true); ci5.frame(drawNan); ci5.key("up", false);
    ok(Number.isFinite(gnan) && gnan > 0, `I10: interactive gauge recovers from NaN on key input (${gnan})`);
    ci5.close();

    // I6: commandPalette same-frame type() + Return AND >300 items
    const ci6 = new ui.Context({ width: 600, height: 400, clock: "manual" });
    const manyCmds = Array.from({ length: 320 }, (_, i) => i === 310 ? "Deploy Rocket" : `Action_${i}`);
    let cpOpen = false, cpPicked = -1;
    const drawMany = (u) => {
        if (cpOpen) { u.openCommandPalette("cp_many"); cpOpen = false; }
        cpPicked = u.commandPalette("cp_many", manyCmds);
    };
    cpOpen = true;
    ci6.frame(drawMany);
    ci6.type("Deploy Rocket");
    ci6.key("return", true);
    ci6.frame(drawMany);
    ci6.key("return", false);
    ok(cpPicked === 310, `I6: commandPalette finds item #310 and picks on same frame as type+return (got ${cpPicked})`);
    ci6.close();

    // I9: alert({ width: "fit" }) stays narrower than viewport
    const ci9 = new ui.Context({ width: 500, height: 120, clock: "manual" });
    let fitR = null;
    const drawFit = (u) => { u.alert("Hi", "Short", { width: "fit" }); fitR = u.lastRect(); };
    ci9.frame(drawFit);
    ci9.frame(drawFit);
    ok(fitR && fitR.width < 300, `I9: alert({ width: 'fit' }) fits content instead of growing (${fitR?.width})`);
    ci9.close();

    // I12: canvas polyline batching + arc(r=0) no-op
    const ci12 = new ui.Context({ width: 200, height: 120, clock: "manual" });
    const pts100 = Array.from({ length: 100 }, (_, i) => [i * 2, 50 + Math.sin(i * 0.2) * 20]);
    ci12.frame((u) => {
        u.canvas("batched", { width: 200, height: 100 }, (g) => {
            g.polyline(pts100, 0x3d7effff, 2);
            g.arc(50, 50, 0, 0, Math.PI, 0xff0000ff, 20);
        });
    });
    ok(ci12.stats().elements <= 5, `I12: 100-point canvas polyline batches into 1 element (${ci12.stats().elements} els)`);
    ci12.close();
}

// 15. Wave 2: Responsive viewport, orientation, heightClass, platform, responsive()
{
    const c = new ui.Context({ width: 390, height: 844, scale: 2, insets: [0, 47, 0, 34], platform: "ios", clock: "manual" });
    ok(c.platform === "ios", `platform override -> ios (got ${c.platform})`);
    ok(c.orientation === "portrait", `390x844 orientation is portrait (got ${c.orientation})`);
    ok(c.sizeClass === "compact", `390x844 sizeClass is compact (got ${c.sizeClass})`);
    ok(c.heightClass === "medium", `390x844 heightClass is medium (got ${c.heightClass})`);
    const vp = c.viewport;
    ok(vp.width === 390 && vp.height === 844 && vp.safeWidth === 390 && vp.safeHeight === 763 && vp.orientation === "portrait" && vp.sizeClass === "compact" && vp.heightClass === "medium" && vp.platform === "ios" && vp.scale === 2,
        `viewport snapshot matches phone portrait (${JSON.stringify(vp)})`);
    ok(c.responsive({ compactPortrait: "cp", compact: "c", portrait: "p", default: "d" }) === "cp", "responsive picks compactPortrait first");
    ok(c.responsive({ compact: "c", portrait: "p", default: "d" }) === "c", "responsive falls back to compact over portrait");
    ok(c.responsive({ portrait: "p", landscape: "l", default: "d" }) === "p", "responsive picks portrait");
    ok(c.responsive({ expanded: "e", default: "d" }) === "d", "responsive falls back to default");
    ok(c.responsive({ expanded: "e" }) === undefined, "responsive returns undefined when no key matches");
    throws(() => c.responsive({ bogus: 1 }), /unknown option/, "responsive rejects unknown breakpoint key");

    // Rotate to phone landscape (844x390): widthClass=expanded, heightClass=compact!
    c.resize(844, 390, { insets: [47, 0, 47, 21] });
    ok(c.orientation === "landscape", "844x390 orientation is landscape");
    ok(c.sizeClass === "expanded", "844x390 sizeClass is expanded");
    ok(c.heightClass === "compact", "844x390 heightClass is compact (<480)");
    ok(c.responsive({ compactHeight: "short", expanded: "wide", default: "d" }) === "short", "responsive picks compactHeight on landscape phone over expanded");
    ok(c.responsive({ expandedLandscape: "el", compactHeight: "short", default: "d" }) === "el", "responsive picks expandedLandscape over compactHeight");
    const vpL = c.viewport;
    ok(vpL.safeWidth === 750 && vpL.safeHeight === 369, `landscape safe dimensions exact (${vpL.safeWidth}x${vpL.safeHeight})`);

    // Tablet portrait (768x1024) & landscape (1024x768)
    c.resize(768, 1024);
    ok(c.sizeClass === "medium" && c.orientation === "portrait" && c.heightClass === "expanded", "768x1024 is medium portrait");
    c.resize(1024, 768);
    ok(c.sizeClass === "expanded" && c.orientation === "landscape" && c.heightClass === "medium", "1024x768 is expanded landscape medium-height");
    c.close();

    // Auto platform detection & invalid platform rejection
    const auto = new ui.Context({ width: 200, height: 200, clock: "manual" });
    ok(["macos", "windows", "linux", "ios", "android"].includes(auto.platform), `auto platform valid (${auto.platform})`);
    auto.close();
    throws(() => new ui.Context({ width: 200, height: 200, platform: "solaris" }), /platform/, "invalid platform throws TypeError");
}

// 16. Wave 2: Adaptive split collapse, WCAG AAA high-contrast themes, densities.comfortable, reducedMotion
{
    const c = new ui.Context({ width: 900, height: 600, clock: "manual" });
    let rA = null, rB = null;
    const drawSplit = (u) => {
        u.split("sp", 0.35, { collapseBelow: 640, collapseOnPortrait: true },
            (u) => { u.box({ id: "pa", width: "grow", height: 40, fill: 0x334455ff }, () => {}); rA = u.lastRect(); },
            (u) => { u.box({ id: "pb", width: "grow", height: 40, fill: 0x445566ff }, () => {}); rB = u.lastRect(); });
    };
    c.frame(drawSplit); c.frame(drawSplit);
    ok(rB.x > rA.x && Math.abs(rA.y - rB.y) <= 2, `split side-by-side at 900x600 (A=${rA.x},${rA.y} B=${rB.x},${rB.y})`);

    // Portrait 700x900 (>640 wide, but portrait -> collapses vertically!)
    c.resize(700, 900);
    c.frame(drawSplit); c.frame(drawSplit);
    ok(rB.y > rA.y && Math.abs(rA.x - rB.x) <= 2, `split collapses vertically on portrait (A=${rA.x},${rA.y} B=${rB.x},${rB.y})`);

    // Narrow landscape 600x400 (<640 -> collapses vertically!)
    c.resize(600, 400);
    c.frame(drawSplit); c.frame(drawSplit);
    ok(rB.y > rA.y && Math.abs(rA.x - rB.x) <= 2, `split collapses vertically below collapseBelow=640`);

    // WCAG AAA high-contrast themes + densities.comfortable + reducedMotion
    ok(ui.themes.highContrastDark.text === 0xffffffff && ui.themes.highContrastDark.bg === 0x000000ff && ui.themes.highContrastDark.borderWidth === 2, "themes.highContrastDark AAA tokens");
    ok(ui.themes.highContrastLight.text === 0x000000ff && ui.themes.highContrastLight.bg === 0xffffffff && ui.themes.highContrastLight.borderWidth === 2, "themes.highContrastLight AAA tokens");
    ok(ui.densities.comfortable.minTarget === 32, "densities.comfortable minTarget is 32");

    c.theme({ reducedMotion: false });
    c.frame((u) => { u.spinner(); u.progressRing(-1); });
    ok(Number.isFinite(c.wakeIn), `animations schedule wakeIn when reducedMotion=false (${c.wakeIn})`);
    c.theme({ reducedMotion: true });
    ok(c.theme().reducedMotion === true, "theme().reducedMotion round-trips");
    c.frame((u) => { u.spinner(); u.progressRing(-1); });
    ok(c.wakeIn === Infinity, `reducedMotion=true suppresses spinner/progressRing wakeups (got ${c.wakeIn})`);
    c.close();
}

// 17. Wave 2: WAI-ARIA modal Tab focus trap, roving arrow keys, cross-platform OS text shortcuts
{
    // Focus trap inside modal: Tab must NEVER activate background button while modal is open
    const c = new ui.Context({ width: 500, height: 400, clock: "manual" });
    let wantOpen = true, bgHit = 0, m1Hit = 0, m2Hit = 0;
    const drawTrap = (u) => {
        if (u.button("BG_Btn")) bgHit++;
        if (wantOpen) { u.openModal("trap"); wantOpen = false; }
        u.modal("trap", (u) => {
            if (u.button("M1")) m1Hit++;
            if (u.button("M2")) m2Hit++;
        });
    };
    c.frame(drawTrap);
    c.frame(drawTrap);
    for (let k = 0; k < 6; k++) {
        c.key("tab", true); c.frame(drawTrap); c.key("tab", false);
        c.key("return", true); c.frame(drawTrap); c.key("return", false);
    }
    ok(bgHit === 0 && m1Hit >= 2 && m2Hit >= 2, `WAI-ARIA modal traps Tab strictly inside modal (bg=${bgHit}, m1=${m1Hit}, m2=${m2Hit})`);

    // Roving arrow keys on tabs, segmented, radio
    let tab = 0, seg = 0, rad = 0;
    const drawRove = (u) => {
        tab = u.tabs("T", ["One", "Two", "Three"], tab);
        seg = u.segmented("S", ["A", "B", "C"], seg);
        rad = u.radio("R", ["X", "Y", "Z"], rad);
    };
    c.close();

    const cr = new ui.Context({ width: 400, height: 300, clock: "manual" });
    cr.frame(drawRove); cr.frame(drawRove);
    // Focus tabs -> Right -> End -> Home
    cr.key("tab", true); cr.frame(drawRove); cr.key("tab", false);
    cr.key("right", true); cr.frame(drawRove); cr.key("right", false);
    ok(tab === 1, `tabs Right arrow advances (got ${tab})`);
    cr.key("end", true); cr.frame(drawRove); cr.key("end", false);
    ok(tab === 2, `tabs End jumps to last (got ${tab})`);
    cr.key("home", true); cr.frame(drawRove); cr.key("home", false);
    ok(tab === 0, `tabs Home jumps to first (got ${tab})`);
    // Focus segmented -> Left wraps to last
    cr.key("tab", true); cr.frame(drawRove); cr.key("tab", false);
    cr.key("left", true); cr.frame(drawRove); cr.key("left", false);
    ok(seg === 2, `segmented Left wraps to last (got ${seg})`);
    // Focus radio -> Down advances
    cr.key("tab", true); cr.frame(drawRove); cr.key("tab", false);
    cr.key("down", true); cr.frame(drawRove); cr.key("down", false);
    ok(rad === 1, `radio Down arrow advances (got ${rad})`);
    cr.close();

    // Cross-platform text editing shortcuts (Cmd+Left, Alt+Backspace, Cmd+Backspace, Ctrl+Delete)
    const ct = new ui.Context({ width: 400, height: 120, clock: "manual" });
    let val = "hello world foo";
    const drawEd = (u) => { val = u.textField("Ed", val, { width: 260 }); };
    ct.frame(drawEd); ct.frame(drawEd);
    ct.key("tab", true); ct.frame(drawEd); ct.key("tab", false);
    // Focus selects all; press Right to put caret at end
    ct.key("right", true); ct.frame(drawEd); ct.key("right", false);
    // Alt+Backspace deletes "foo"
    ct.key("backspace", true, { alt: true }); ct.frame(drawEd); ct.key("backspace", false);
    ok(val === "hello world ", `Alt+Backspace deletes previous word (got "${val}")`);
    // Cmd+Left jumps to line start, then Ctrl+Delete deletes "hello "
    ct.key("left", true, { super: true }); ct.frame(drawEd); ct.key("left", false);
    ct.key("delete", true, { ctrl: true }); ct.frame(drawEd); ct.key("delete", false);
    ok(val === "world ", `Cmd+Left + Ctrl+Delete deletes next word (got "${val}")`);
    // Move to end and Cmd+Backspace deletes entire line left of caret
    ct.key("right", true, { super: true }); ct.frame(drawEd); ct.key("right", false);
    ct.key("backspace", true, { super: true }); ct.frame(drawEd); ct.key("backspace", false);
    ok(val === "", `Cmd+Right + Cmd+Backspace clears line (got "${val}")`);
    ct.close();
}

// 18. Wave 2: Adaptive dialog (sheet on compact portrait phone vs Windows/macOS button order), button/text variants, navRail extended, emptyState, timeline, keyValue, progressRing, kbd
{
    // Phone portrait (390x844): dialog adapts to bottom Action Sheet (full width, bottom-aligned)
    const cp = new ui.Context({ width: 390, height: 844, platform: "ios", clock: "manual" });
    let openP = true, resP = null, bodyR = null;
    const drawPhoneDlg = (u) => {
        if (openP) { u.openDialog("pdlg"); openP = false; }
        resP = u.dialog("pdlg", { title: "Delete Item", message: "This cannot be undone.", destructive: true, confirmLabel: "Delete", cancelLabel: "Keep" }, (u) => {
            u.box({ id: "probe", width: "grow", height: 10, fill: 0x223344ff }, () => {});
            bodyR = u.lastRect();
        });
    };
    cp.frame(drawPhoneDlg); cp.frame(drawPhoneDlg);
    ok(bodyR && bodyR.y > 500 && bodyR.width > 300, `phone portrait dialog renders as full-width bottom Action Sheet (y=${bodyR?.y}, w=${bodyR?.width})`);
    cp.close();

    // Desktop macOS vs Windows button order: macOS [Cancel][Confirm], Windows [Confirm][Cancel]
    function dialogButtonXs(plat) {
        const c = new ui.Context({ width: 900, height: 600, platform: plat, clock: "manual" });
        let trig = true, res = null;
        const draw = (u) => {
            if (trig) { u.openDialog("dd"); trig = false; }
            res = u.dialog("dd", { title: "Confirm", message: "Proceed?", confirmLabel: "Yes", cancelLabel: "No" });
        };
        c.frame(draw); c.frame(draw);
        // Click left-most vs right-most of dialog footer by inspecting Tab order:
        // First Tab focuses first button in visual order!
        c.key("tab", true); c.frame(draw); c.key("tab", false);
        c.key("return", true); c.frame(draw); c.key("return", false);
        c.close();
        return res;
    }
    ok(dialogButtonXs("macos") === "cancel", `macOS dialog orders [Cancel] before [Confirm]`);
    ok(dialogButtonXs("windows") === "confirm", `Windows dialog orders [Confirm] before [Cancel]`);

    // Button variants, disabled/loading block clicks, text variants, navRail extended, emptyState, timeline, keyValue, progressRing, kbd
    const cd = new ui.Context({ width: 960, height: 700, platform: "macos", clock: "manual" });
    let disHit = false, loadHit = false, priHit = false, ctaHit = false, rDis = null, rLoad = null, rPri = null, rCta = null, rRail = null;
    let kv0 = null, kv1 = null, kv2 = null;
    const drawAll = (u) => {
        u.row({ width: "grow", gap: 8 }, (u) => {
            u.navRail("ext", ["Overview", "Deployments", "Settings"], 0, { extended: true });
            rRail = u.lastRect();
            u.column({ width: "grow", gap: 8 }, (u) => {
                u.text("Release Overview", { variant: "title" });
                u.text("Subtitle line", { variant: "subtitle" });
                u.text("Caption metadata", { variant: "caption", align: "end" });
                u.text("const v = 42;", { variant: "mono" });
                u.row({ gap: 8 }, (u) => {
                    if (u.button("Save", { variant: "primary" })) priHit = true; rPri = u.lastRect();
                    if (u.button("Disabled", { disabled: true })) disHit = true; rDis = u.lastRect();
                    if (u.button("Loading", { loading: true })) loadHit = true; rLoad = u.lastRect();
                    u.button("Ghost", { variant: "ghost" });
                    u.button("Delete", { variant: "danger" });
                    u.kbd("Mod+Shift+K");
                    u.progressRing(0.72, { size: 42, label: "72%" });
                });
                u.keyValue("kv", [
                    { key: "Cluster", value: "us-east-1", badge: "LIVE", badgeColor: 0x2ea043ff },
                    { key: "Version", value: "v2.4.0" },
                    { key: "Nodes", value: "24" },
                ], { columns: "auto" });
                u.timeline("tl", [
                    { title: "Build passed", subtitle: "Clang + GCC clean", time: "2m ago", kind: "success" },
                    { title: "Canary warning", time: "5m ago", kind: "warning" },
                    { title: "Rolled back", time: "12m ago", kind: "error" },
                ]);
                if (u.emptyState("No Alerts", "All services nominal.", { action: "Refresh", icon: "search" })) ctaHit = true;
                rCta = u.lastRect();
            });
        });
    };
    cd.frame(drawAll); cd.frame(drawAll);
    ok(rRail && rRail.width >= 180, `extended navRail renders wide desktop sidebar (${rRail?.width}pt)`);
    // Click primary, disabled, loading buttons
    for (const r of [rPri, rDis, rLoad]) {
        cd.pointer({ x: r.x + r.width / 2, y: r.y + r.height / 2, buttons: 1 }); cd.frame(drawAll);
        cd.pointer({ x: r.x + r.width / 2, y: r.y + r.height / 2, buttons: 0 }); cd.frame(drawAll);
    }
    ok(priHit === true && disHit === false && loadHit === false, `button variants honor disabled/loading (pri=${priHit}, dis=${disHit}, load=${loadHit})`);
    // Click emptyState CTA (bottom center of emptyState card)
    cd.pointer({ x: rCta.x + rCta.width / 2, y: rCta.y + rCta.height - 26, buttons: 1 }); cd.frame(drawAll);
    cd.pointer({ x: rCta.x + rCta.width / 2, y: rCta.y + rCta.height - 26, buttons: 0 }); cd.frame(drawAll);
    ok(ctaHit === true, "emptyState CTA click returns true");

    // kbd adapts "Mod" between macOS ("Cmd") and Windows ("Ctrl")
    const km = new ui.Context({ width: 200, height: 60, platform: "macos", clock: "manual" });
    km.frame((u) => u.kbd("Mod+K"));
    const pm = new Uint8Array(km.pixels());
    km.close();
    const kw = new ui.Context({ width: 200, height: 60, platform: "windows", clock: "manual" });
    kw.frame((u) => u.kbd("Mod+K"));
    const pw = kw.pixels();
    let kdiff = 0;
    for (let i = 0; i < pm.length; i++) if (pm[i] !== pw[i]) kdiff++;
    ok(kdiff > 30, `kbd('Mod+K') renders distinct Cmd vs Ctrl on macOS vs Windows (${kdiff} diffs)`);
    kw.close();

    // Strict option-bag rejection on Wave 2 methods
    cd.frame((u) => {
        throws(() => u.button("x", { variant: "neon" }), /TypeError/, "button rejects unknown variant");
        throws(() => u.button("x", { bogus: 1 }), /unknown option/, "button rejects unknown option");
        throws(() => u.text("x", { variant: "huge" }), /TypeError/, "text rejects unknown variant");
        throws(() => u.text("x", { align: "justify" }), /TypeError/, "text rejects unknown align");
        throws(() => u.navRail("n", ["a"], 0, { bogus: 1 }), /unknown option/, "navRail rejects unknown option");
        throws(() => u.split("s", 0.5, { bogus: 1 }, () => {}, () => {}), /unknown option/, "split rejects unknown option");
        throws(() => u.dialog("d", { kind: "fatal" }), /TypeError/, "dialog rejects unknown kind");
        throws(() => u.emptyState("a", "b", { icon: "rocket" }), /TypeError/, "emptyState rejects unknown icon");
        throws(() => u.timeline("t", [{ title: "a", kind: "nope" }]), /TypeError/, "timeline rejects unknown kind");
        throws(() => u.keyValue("k", [{ key: "a", value: "b" }], { columns: "manual" }), /TypeError/, "keyValue rejects invalid columns string");
        throws(() => u.progressRing(0.5, { bogus: 1 }), /unknown option/, "progressRing rejects unknown option");
    });
    void [kv0, kv1, kv2];
    cd.close();
}

// 19. Wave 3: Final 8 unified top-100 components (listItem, statusDot, avatarGroup, buttonGroup, pinInput, segmentedBar, copyField, sparkline)
{
    const c = new ui.Context({ width: 520, height: 640, clock: "manual" });
    let liHit = false, liDisHit = false, bgClick = -1, pin = "12", copied = false;
    let rLi = null, rDis = null, rBg = null, rPin = null, rCopy = null;
    const draw = (u) => {
        u.column({ width: "grow", padding: 12, gap: 8 }, (u) => {
            if (u.listItem("Notifications", { subtitle: "Push & email", avatar: "Ada Lovelace", trailing: "On", badge: "3", chevron: true })) liHit = true;
            rLi = u.lastRect();
            if (u.listItem("Billing", { disabled: true, chevron: true })) liDisHit = true;
            rDis = u.lastRect();
            u.statusDot("All systems operational", { kind: "online", pulse: true });
            u.avatarGroup(["Ada Lovelace", "Alan Turing", "Grace Hopper", "Linus Torvalds", "Ken Thompson"], { max: 3, size: 28 });
            bgClick = u.buttonGroup("Range", [{ label: "1H", active: true }, "24H", { label: "7D", disabled: true }]);
            rBg = u.lastRect();
            pin = u.pinInput("Code", pin, { length: 6, numeric: true, help: "Enter 6-digit code" });
            rPin = u.lastRect();
            u.segmentedBar("Storage", [
                { label: "Apps", value: 42 },
                { label: "Media", value: 28 },
                { label: "System", value: 18 },
            ], { total: 100 });
            copied = u.copyField("API Token", "dyna_live_abc123xyz", { masked: false });
            rCopy = u.lastRect();
            u.sparkline("CPU", new Float64Array([12, 18, 15, 29, 44, 38, 51]), { width: 120, height: 26, fill: true });
        });
    };
    c.frame(draw); c.frame(draw);
    ok(Number.isFinite(c.wakeIn), "pulsing statusDot schedules wakeup when reducedMotion=false");
    c.theme({ reducedMotion: true });
    c.frame(draw);
    ok(c.wakeIn === Infinity, "pulsing statusDot respects reducedMotion=true (wakeIn=Infinity)");
    c.theme({ reducedMotion: false });
    c.frame(draw);

    // Click enabled listItem vs disabled listItem
    c.pointer({ x: rLi.x + 20, y: rLi.y + rLi.height / 2, buttons: 1 }); c.frame(draw);
    c.pointer({ x: rLi.x + 20, y: rLi.y + rLi.height / 2, buttons: 0 }); c.frame(draw);
    c.pointer({ x: rDis.x + 20, y: rDis.y + rDis.height / 2, buttons: 1 }); c.frame(draw);
    c.pointer({ x: rDis.x + 20, y: rDis.y + rDis.height / 2, buttons: 0 }); c.frame(draw);
    ok(liHit === true && liDisHit === false, `listItem honors click & disabled (hit=${liHit}, dis=${liDisHit})`);

    // Click second button ("24H") in buttonGroup
    const b1 = c.lastRect(); // note: check item rect via pointer on center of buttonGroup
    void b1;
    c.pointer({ x: rBg.x + rBg.width * 0.5, y: rBg.y + rBg.height / 2, buttons: 1 }); c.frame(draw);
    c.pointer({ x: rBg.x + rBg.width * 0.5, y: rBg.y + rBg.height / 2, buttons: 0 }); c.frame(draw);
    ok(bgClick === 1, `buttonGroup center button click returned index 1 (got ${bgClick})`);

    // Focus pinInput, type "3a45", verify non-digit 'a' filtered out, then Backspace retreats
    c.pointer({ x: rPin.x + 12, y: rPin.y + rPin.height / 2, buttons: 1 }); c.frame(draw);
    c.pointer({ x: rPin.x + 12, y: rPin.y + rPin.height / 2, buttons: 0 }); c.frame(draw);
    c.type("3a45"); c.frame(draw);
    ok(pin === "12345", `numeric pinInput appended digits & skipped 'a' (got "${pin}")`);
    c.key("backspace", true); c.frame(draw); c.key("backspace", false);
    ok(pin === "1234", `pinInput Backspace removed last digit (got "${pin}")`);

    // Click Copy button at right edge of copyField
    c.pointer({ x: rCopy.x + rCopy.width - 18, y: rCopy.y + rCopy.height - 14, buttons: 1 }); c.frame(draw);
    c.pointer({ x: rCopy.x + rCopy.width - 18, y: rCopy.y + rCopy.height - 14, buttons: 0 }); c.frame(draw);
    ok(copied === true, "copyField Copy button click returns true");

    // Strict option-bag validation on all 8 new components
    c.frame((u) => {
        throws(() => u.listItem("a", { bogus: 1 }), /unknown option/, "listItem rejects unknown option");
        throws(() => u.statusDot("a", { kind: "purple" }), /TypeError/, "statusDot rejects invalid kind");
        throws(() => u.avatarGroup(["a"], { max: 0 }), /RangeError/, "avatarGroup rejects max: 0");
        throws(() => u.buttonGroup("b", ["x"], { bogus: 1 }), /unknown option/, "buttonGroup rejects unknown option");
        throws(() => u.pinInput("p", "", { length: 1 }), /RangeError/, "pinInput rejects length: 1");
        throws(() => u.segmentedBar("s", []), /RangeError/, "segmentedBar rejects empty segments");
        throws(() => u.copyField("c", "v", { bogus: 1 }), /unknown option/, "copyField rejects unknown option");
        throws(() => u.sparkline("sp", [1, 2], { bogus: 1 }), /unknown option/, "sparkline rejects unknown option");
    });
    c.close();
}

// 20. Regression tests for review fixes (C1, C3, I5-I8, I10, M11, M13)
{
    // C1: responsive() validates proxy options before dereferencing Context (no UAF on close)
    {
        const c = new ui.Context({ width: 400, height: 300, clock: "manual" });
        const hostile = new Proxy({ default: 1 }, {
            ownKeys() { c.close(); return ["default"]; },
            getOwnPropertyDescriptor() { return { enumerable: true, configurable: true }; },
        });
        throws(() => c.responsive(hostile), /closed/, "C1: responsive() rejects context closed by Proxy ownKeys");
    }

    // C3: NEON glyph blend over transparent clear buffer preserves exact destination alpha
    {
        const c = new ui.Context({ width: 160, height: 48, scale: 2, clear: 0x00000100, clock: "manual" });
        c.theme({ bg: 0x00000000 });
        c.frame((u) => { u.text("WWWWMMMM0000", { color: 0xffffffff, variant: "title" }); });
        c.frame((u) => { u.text("WWWWMMMM0000", { color: 0xffffffff, variant: "title" }); });
        const px = c.pixels();
        let nonZero = 0, partialAlpha = 0, badAlpha = 0;
        for (let i = 0; i < px.length; i += 4) {
            const r = px[i], g = px[i + 1], a = px[i + 3];
            if (r > 0 || a > 0) {
                nonZero++;
                if (a > 0 && a < 255) partialAlpha++;
                if (r !== g || Math.abs(a - r) > 1) badAlpha++;
            }
        }
        ok(nonZero > 200 && partialAlpha > 40 && badAlpha === 0,
            `C3: transparent glyph raster alpha matches coverage (nz=${nonZero}, partial=${partialAlpha}, bad=${badAlpha})`);
        c.close();
    }

    // I5 + I7: copyField same-frame "Copied" visual + internal clipboard paste into pinInput + IME + font 0 mask
    {
        const c = new ui.Context({ width: 420, height: 220, platform: "macos", clock: "manual" });
        let pin = "12", copied = false, rCopy = null, rPin = null;
        const draw = (u) => {
            u.column({ width: "grow", padding: 10, gap: 10 }, (u) => {
                copied = u.copyField("OTP", "987654", { masked: false });
                rCopy = u.lastRect();
                pin = u.pinInput("Code", pin, { length: 6, numeric: true });
                rPin = u.lastRect();
            });
        };
        c.frame(draw); c.frame(draw);
        const beforeClick = new Uint8Array(c.pixels());
        c.pointer({ x: rCopy.x + rCopy.width - 18, y: rCopy.y + rCopy.height - 14, buttons: 1 }); c.frame(draw);
        c.pointer({ x: rCopy.x + rCopy.width - 18, y: rCopy.y + rCopy.height - 14, buttons: 0 }); c.frame(draw);
        const onClick = c.pixels();
        let clickDiff = 0;
        for (let i = 0; i < beforeClick.length; i++) if (beforeClick[i] !== onClick[i]) clickDiff++;
        ok(copied === true && clickDiff > 20, `I5: copyField renders Copied on click frame (diff=${clickDiff})`);

        // Focus pinInput, verify IME textInput caret rect, paste clipboard with Cmd+V
        c.pointer({ x: rPin.x + 12, y: rPin.y + rPin.height / 2, buttons: 1 }); c.frame(draw);
        c.pointer({ x: rPin.x + 12, y: rPin.y + rPin.height / 2, buttons: 0 }); c.frame(draw);
        ok(c.textInput !== null && c.textInput.width > 0 && c.textInput.height > 0,
            `I7: focused pinInput exposes IME textInput rect (${JSON.stringify(c.textInput)})`);
        c.key("v", true, { super: true }); c.frame(draw); c.key("v", false);
        ok(pin === "129876", `I5+I7: Cmd+V pastes copyField internal clipboard into pinInput (got "${pin}")`);

        // Same-frame Backspace + digit processed chronologically
        c.key("backspace", true); c.key("backspace", false);
        c.type("5"); c.frame(draw);
        ok(pin === "129875", `I7: same-frame Backspace+type is chronological (got "${pin}")`);
        c.close();

        // Vector mask dots render visibly even on ASCII-only embedded font 0
        const cm = new ui.Context({ width: 320, height: 90, clock: "manual" });
        cm.theme({ font: 0 });
        cm.frame((u) => { u.pinInput("M", "", { length: 4, mask: true }); });
        const emptyPx = new Uint8Array(cm.pixels());
        cm.frame((u) => { u.pinInput("M", "1234", { length: 4, mask: true }); });
        const filledPx = cm.pixels();
        let maskDiff = 0;
        for (let i = 0; i < emptyPx.length; i++) if (emptyPx[i] !== filledPx[i]) maskDiff++;
        ok(maskDiff > 40, `I7: masked pinInput draws vector dots under font 0 (diff=${maskDiff})`);
        cm.close();
    }

    // I6 + M13: listItem & kbd restore lastRect to outer container; kbd("Mod++") preserves literal '+'
    {
        const c = new ui.Context({ width: 420, height: 140, platform: "macos", clock: "manual" });
        let rLi = null, rKbd = null;
        const drawPlus = (u) => {
            u.column({ width: "grow", padding: 8, gap: 8 }, (u) => {
                u.listItem("Alerts", { subtitle: "Push notifications", badge: "9" });
                rLi = u.lastRect();
                u.kbd("Mod++");
                rKbd = u.lastRect();
            });
        };
        c.frame(drawPlus); c.frame(drawPlus);
        const pxPlus = new Uint8Array(c.pixels());
        c.frame((u) => {
            u.column({ width: "grow", padding: 8, gap: 8 }, (u) => {
                u.listItem("Alerts", { subtitle: "Push notifications", badge: "9" });
                u.kbd("Mod");
            });
        });
        const pxMod = c.pixels();
        let plusDiff = 0;
        for (let i = 0; i < pxPlus.length; i++) if (pxPlus[i] !== pxMod[i]) plusDiff++;
        ok(rLi && rLi.width > 300, `I6: listItem lastRect spans full row (w=${rLi?.width})`);
        ok(rKbd && rKbd.width >= 45 && plusDiff > 20, `I6+M13: kbd('Mod++') keeps '+' and full lastRect (w=${rKbd?.width}, diff=${plusDiff})`);
        c.close();
    }

    // I8: collapsed split restores lastRect and preserves child ID scope across collapse/expand
    {
        const c = new ui.Context({ width: 900, height: 500, clock: "manual" });
        let rSplit = null, rHdr = null, openWide = false, openNarrow = false;
        const draw = (u) => {
            u.split("sp_id", 0.4, { collapseBelow: 640 },
                (u) => {
                    openWide = u.collapsing("PaneA", { defaultOpen: true }, (u) => {
                        u.text("Visible inside PaneA");
                    });
                    rHdr = u.lastRect();
                },
                (u) => { u.box({ id: "pb2", width: "grow", height: 40, fill: 0x334455ff }, () => {}); });
            rSplit = u.lastRect();
        };
        c.frame(draw); c.frame(draw);
        // Click header to toggle PaneA closed while expanded
        c.pointer({ x: rHdr.x + 12, y: rHdr.y + 10, buttons: 1 }); c.frame(draw);
        c.pointer({ x: rHdr.x + 12, y: rHdr.y + 10, buttons: 0 }); c.frame(draw);
        ok(openWide === false, "I8: collapsing header closed while expanded");
        // Shrink below 640px: collapsed split keeps same ID scope so PaneA stays closed and rSplit is outer container
        c.resize(500, 500);
        c.frame((u) => {
            u.split("sp_id", 0.4, { collapseBelow: 640 },
                (u) => { openNarrow = u.collapsing("PaneA", { defaultOpen: true }, (u) => { u.text("Visible"); }); },
                (u) => { u.box({ id: "pb2", width: "grow", height: 40, fill: 0x334455ff }, () => {}); });
            rSplit = u.lastRect();
        });
        ok(openNarrow === false && rSplit && rSplit.height >= 60,
            `I8: collapsed split preserves child state & outer lastRect (open=${openNarrow}, h=${rSplit?.height})`);
        c.close();
    }

    // I10: canvas.polyline stops reading point[1] if point[0] getter throws
    {
        const c = new ui.Context({ width: 200, height: 120, clock: "manual" });
        let readY = false;
        const badPt = [0, 0];
        Object.defineProperty(badPt, 0, { get() { throw new Error("boom0"); } });
        Object.defineProperty(badPt, 1, { get() { readY = true; return 5; } });
        let caught = null;
        try {
            c.frame((u) => { u.canvas("cv", { width: 100, height: 60 }, (s) => { s.polyline([badPt, [10, 10]], 0xffffffff); }); });
        } catch (e) { caught = e; }
        ok(caught && /boom0/.test(caught.message) && readY === false, "I10: polyline does not read [1] after [0] throws");
        c.close();
    }

    // M11: mouse-clicking an unselected tab focuses it so Tab moves forward to next widget
    {
        const c = new ui.Context({ width: 400, height: 200, clock: "manual" });
        let tab = 0, beforeHit = 0, afterHit = 0, rTabs = null;
        const draw = (u) => {
            u.column({ padding: 8, gap: 8 }, (u) => {
                if (u.button("Before")) beforeHit++;
                tab = u.tabs("T_m11", ["One", "Two", "Three"], tab);
                rTabs = u.lastRect();
                if (u.button("After")) afterHit++;
            });
        };
        c.frame(draw); c.frame(draw);
        // Click "Two" (center of tabs bar)
        c.pointer({ x: rTabs.x + rTabs.width * 0.5, y: rTabs.y + rTabs.height / 2, buttons: 1 }); c.frame(draw);
        c.pointer({ x: rTabs.x + rTabs.width * 0.5, y: rTabs.y + rTabs.height / 2, buttons: 0 }); c.frame(draw);
        // Press Tab then Return: must hit "After", not "Before"
        c.key("tab", true); c.frame(draw); c.key("tab", false);
        c.key("return", true); c.frame(draw); c.key("return", false);
        ok(tab === 1 && afterHit === 1 && beforeHit === 0,
            `M11: mouse-clicked tab sets focus so Tab advances to After (tab=${tab}, after=${afterHit}, before=${beforeHit})`);
        c.close();
    }

    // Raster & hash-index invariants for JS mutation proof (ui_round_fill chord-span, ui_tris_raster MSAA-16, ui_bht_lookup >64, 4-wide glyph tail)
    {
        // Large circle chord-span + polygon MSAA-16 zero-seam diagonal
        const c = new ui.Context({ width: 160, height: 160, clear: 0x102030ff, clock: "manual" });
        c.theme({ bg: 0x00000000 });
        const draw = (u) => {
            u.canvas("cv_mut", { width: 150, height: 150 }, (s) => {
                s.circle(40, 40, 30, 0xff8040ff);
                s.polygon([[80, 10], [140, 10], [140, 70], [80, 70]], 0x30c060ff);
            });
        };
        c.frame(draw); c.frame(draw);
        const px = c.pixels();
        const at = (x, y) => { const o = (y * 160 + x) * 4; return [px[o], px[o + 1], px[o + 2], px[o + 3]]; };
        const cc = at(40 + 8, 40 + 8);
        const co = at(20 + 8, 20 + 8);
        const corner = at(12 + 8, 12 + 8);
        ok(cc[0] === 0xff && cc[1] === 0x80 && cc[2] === 0x40 && co[0] === 0xff && co[1] === 0x80 && co[2] === 0x40
            && corner[0] === 0x10 && corner[1] === 0x20 && corner[2] === 0x30,
            `circle chord-span exact interior & rejected exterior (center=${cc} chord=${co} corner=${corner})`);
        let polyBad = 0;
        for (let y = 14; y <= 66; y++) {
            for (let x = 84; x <= 136; x++) {
                const p = at(x + 8, y + 8);
                if (p[0] !== 0x30 || p[1] !== 0xc0 || p[2] !== 0x60) polyBad++;
            }
        }
        ok(polyBad === 0, `MSAA-16 polygon interior & shared diagonal exact (bad=${polyBad})`);
        c.close();

        // 1x glyphs (5..7px wide) exercise 4-wide tail without smearing anti-aliased pixels solid
        const cg = new ui.Context({ width: 120, height: 40, scale: 1, clear: 0x00000100, clock: "manual" });
        cg.theme({ bg: 0x00000000 });
        cg.frame((u) => { u.text("oooooooooo", { color: 0xffffffff, variant: "subtitle" }); });
        cg.frame((u) => { u.text("oooooooooo", { color: 0xffffffff, variant: "subtitle" }); });
        const gpx = cg.pixels();
        let gSolid = 0, gPartial = 0;
        for (let i = 0; i < gpx.length; i += 4) {
            const a = gpx[i + 3];
            if (a === 255) gSolid++;
            else if (a > 0) gPartial++;
        }
        ok(gPartial > 40 && gPartial > gSolid, `4-wide glyph tail preserves smooth AA (partial=${gPartial}, solid=${gSolid})`);
        cg.close();

        // >64 named boxes engage ui_bht open-addressing hash index for O(1) lastRect lookup
        const cb = new ui.Context({ width: 300, height: 1200, clock: "manual" });
        let r0 = null, r79 = null;
        const drawMany = (u) => {
            u.column({ gap: 2 }, (u) => {
                for (let i = 0; i < 80; i++) {
                    u.box({ id: "bht_" + i, width: 100, height: 10, fill: 0x223344ff }, () => {});
                    if (i === 0) r0 = u.lastRect();
                    if (i === 79) r79 = u.lastRect();
                }
            });
        };
        cb.frame(drawMany); cb.frame(drawMany);
        ok(r0 && r79 && r79.y > r0.y + 800, `ui_bht hash index resolves exact box rects for >64 boxes (y0=${r0?.y}, y79=${r79?.y})`);
        cb.close();
    }

    // 21. Responsive & visual audit regressions (mobile, tablet, desktop)
    {
        // (a) Narrow copyField preserves Copy button clickability inside DYN_UI_CLIP_ONLY container
        const cc = new ui.Context({ width: 240, height: 120, clock: "manual" });
        let cfRect = null, copied = false;
        const drawCf = (u) => {
            u.card("Token", () => {
                if (u.copyField("CLI Connect", "dyna cluster connect prod-us-east-1-very-long-hostname")) copied = true;
                cfRect = u.lastRect();
            });
        };
        cc.frame(drawCf); cc.frame(drawCf);
        cc.pointer({ x: cfRect.x + cfRect.width - 14, y: cfRect.y + cfRect.height - 12, buttons: 1 }); cc.frame(drawCf);
        cc.pointer({ x: cfRect.x + cfRect.width - 14, y: cfRect.y + cfRect.height - 12, buttons: 0 }); cc.frame(drawCf);
        ok(copied === true, `narrow copyField preserves full clickable Copy button (rect=${JSON.stringify(cfRect)})`);
        cc.close();

        // (b) pinInput renders visible label above digit boxes while keeping lastRect() on interactive row
        const cp = new ui.Context({ width: 320, height: 160, clock: "manual" });
        let rNamed = null, rAnon = null;
        cp.frame((u) => { u.pinInput("2FA PIN", "12", { length: 4 }); rNamed = u.lastRect(); });
        cp.frame((u) => { u.pinInput("2FA PIN", "12", { length: 4 }); rNamed = u.lastRect(); });
        cp.frame((u) => { u.pinInput("##pin", "12", { length: 4 }); rAnon = u.lastRect(); });
        cp.frame((u) => { u.pinInput("##pin", "12", { length: 4 }); rAnon = u.lastRect(); });
        ok(rNamed && rAnon && rNamed.y > rAnon.y + 8 && Math.abs(rNamed.height - rAnon.height) < 1,
            `pinInput renders visible label above digit row (yNamed=${rNamed?.y}, yAnon=${rAnon?.y})`);
        cp.close();

        // (c) split pane wraps u.text({ wrap: true }) vertically to pane width instead of single-line overflow
        const cs = new ui.Context({ width: 420, height: 300, clock: "manual" });
        let rWrap = null;
        const drawSp = (u) => {
            u.split("##spw", 0.5, () => u.label("Left"), () => {
                u.text("Hello, this is a long paragraph inside a split pane that must wrap across multiple lines cleanly.", { wrap: true });
                rWrap = u.lastRect();
            });
        };
        cs.frame(drawSp); cs.frame(drawSp);
        ok(rWrap && rWrap.width <= 210 && rWrap.height >= 45,
            `split pane wraps text vertically to pane width (w=${rWrap?.width}, h=${rWrap?.height})`);
        cs.close();

        // (d) grid equalizes mixed-height stat cards in the same row
        const cg = new ui.Context({ width: 800, height: 240, clock: "manual" });
        let s0 = null, s1 = null;
        const drawGr = (u) => {
            u.grid({ columns: 2, gap: 10 }, () => {
                u.stat("Requests", "48.9k", { delta: "+12%", trend: "up", sparkline: [1, 2, 3, 4, 5] }); s0 = u.lastRect();
                u.stat("Error Rate", "0.04%", { delta: "nominal", trend: "flat" }); s1 = u.lastRect();
            });
        };
        cg.frame(drawGr); cg.frame(drawGr);
        ok(s0 && s1 && Math.abs(s0.height - s1.height) < 1 && s0.height >= 60,
            `grid stretches mixed-height stat cards to equal row height (h0=${s0?.height}, h1=${s1?.height})`);
        cg.close();

        // (e) compact navRail preserves enough width for "Telemetry" next to a wide sibling panel
        const cn = new ui.Context({ width: 844, height: 390, scale: 2, insets: [47, 0, 47, 21], touch: true, clock: "manual" });
        cn.theme({ ...ui.themes.dark, font: 1, fontSize: 13 });
        let rRail = null;
        const drawNr = (u) => {
            u.row({ width: "grow", height: "grow", gap: 0 }, () => {
                u.navRail("##nr", ["Overview", "Telemetry", "Security", "Settings"], 0);
                rRail = u.lastRect();
                u.panel("##p", () => u.text("A very wide dashboard body".repeat(10)));
            });
        };
        cn.frame(drawNr); cn.frame(drawNr);
        ok(rRail && rRail.width >= 82, `compact navRail keeps label-safe min width under sibling shrink (w=${rRail?.width})`);
        cn.close();

        // (f) single-line textField in touch mode vertically centers IME caret inside 44pt box
        const ct = new ui.Context({ width: 412, height: 300, scale: 2, touch: true, clock: "manual" });
        let rTf = null;
        const drawTf = (u) => { u.textField("Name", "Ada"); rTf = u.lastRect(); };
        ct.frame(drawTf); ct.frame(drawTf);
        ct.pointer({ kind: "touch", x: rTf.x + 20, y: rTf.y + rTf.height / 2, buttons: 1 }); ct.frame(drawTf);
        ct.pointer({ kind: "touch", x: rTf.x + 20, y: rTf.y + rTf.height / 2, buttons: 0 }); ct.frame(drawTf);
        const ti = ct.textInput;
        const topGap = ti ? (ti.y - rTf.y) : -1;
        const botGap = ti ? ((rTf.y + rTf.height) - (ti.y + ti.height)) : -1;
        ok(ti && Math.abs(topGap - botGap) <= 2,
            `touch textField vertically centers text/caret inside 44pt box (topGap=${topGap.toFixed(1)}, botGap=${botGap.toFixed(1)})`);
        ct.close();
    }
}

print(`test_ui_rich: ${pass} pass, ${fail} fail`);
if (fail) throw new Error(`${fail} failures`);
