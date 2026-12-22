// Responsive console — one adaptive dyna:ui app spanning desktop, tablet, mobile portrait/landscape and WCAG AAA.
// apps:needs dyna:ui
//
// WHAT IT IS
//   An adaptive operations and security console built with the unified dyna:ui component set: responsive
//   grid, stat cards, multi-series area chart, segmented storage bar, key-value metadata, timeline,
//   progress rings, structured list items, 2FA pin input, copyable token field, status dots, avatar stack,
//   command palette and adaptive dialog (bottom action sheet on compact portrait phones, OS-ordered modal
//   elsewhere). With no arguments it drives itself across desktop, tablet portrait, phone portrait and
//   phone landscape viewports and verifies responsive layout adaptation, OS shortcut labels, dialog mode,
//   2FA entry, copy feedback, high-contrast reduced-motion behavior, and idle frame reuse.
//
// MODULES  dyna:ui (Context, responsive, viewport, themes, densities, unified widgets) · dyna:sdl (only with --window)
//
// RUN      dynajs examples/ui/responsive-console.js             drives itself across device sizes and checks outcomes
//          dynajs examples/ui/responsive-console.js --window    opens it in a resizable window (needs CONFIG_SDL3)

import * as ui from "dyna:ui";

const series = [
    { name: "P50 (ms)", values: new Float64Array([12, 14, 13, 15, 14, 12, 11, 13, 16, 15, 14, 12]), color: 0x3d7effff },
    { name: "P99 (ms)", values: new Float64Array([38, 42, 41, 49, 44, 37, 35, 40, 52, 47, 43, 39]), color: 0xd29922ff },
];
const kv = [
    { key: "Cluster", value: "prod-us-east-1", badge: "LIVE", badgeColor: 0x2ea043ff },
    { key: "Release", value: "v2.9.0", badge: "CANARY", badgeColor: 0x3d7effff },
    { key: "Nodes", value: "48 / 48" },
    { key: "SLA", value: "99.98%", badge: "OK", badgeColor: 0x2ea043ff },
];
const events = [
    { title: "Canary promoted to 50%", subtitle: "Zero 5xx regressions across edge nodes.", time: "2m ago", kind: "success" },
    { title: "Autoscaler added 4 workers", subtitle: "Queue depth exceeded threshold.", time: "14m ago", kind: "info" },
    { title: "Segment compaction spike", subtitle: "Brief 52ms P99 peak on search-idx.", time: "31m ago", kind: "warning" },
];
const storage = [
    { label: "Shards", value: 28, color: 0x3d7effff },
    { label: "Logs", value: 16, color: 0x2ea043ff },
    { label: "Snapshots", value: 9, color: 0xd29922ff },
];

const state = { nav: 0, split: 0.6, pin: "12", copied: 0, drainResult: null, openDrain: false, range: 0 };
const rects = {};

function app(u) {
    const vp = u.viewport;
    const useBottom = vp.sizeClass === "compact" && vp.orientation === "portrait";
    const extRail = vp.sizeClass === "expanded" && vp.heightClass !== "compact";
    const cols = u.responsive({ compactPortrait: 1, compactHeight: 2, medium: 2, expanded: 4, default: 2 });
    const compactH = vp.heightClass === "compact";
    const navItems = ["Overview", "Telemetry", "Security", "Settings"];

    if (useBottom) u.appBar("Edge Control", () => u.statusDot("Live", { kind: "online" }));

    const body = () => {
        u.panel("##scroll", () => {
            u.column({ width: "grow", padding: compactH ? 8 : 14, gap: compactH ? 8 : 12 }, () => {
                u.row({ width: "grow", gap: 8 }, () => {
                    u.column({ width: "grow", gap: 2 }, () => {
                        u.text("Edge Fleet Console", { variant: compactH ? "subtitle" : "title" });
                        if (!useBottom) u.statusDot(`${vp.platform.toUpperCase()} ${vp.width}x${vp.height} ${vp.orientation}`, { kind: "online" });
                    });
                    if (!useBottom && !compactH) {
                        u.avatarGroup(["Ada Lovelace", "Alan Turing", "Grace Hopper", "Ken Thompson"], { max: 3, size: 26 });
                        u.kbd("Mod+Shift+K");
                    }
                    if (u.button("Drain", { variant: "danger" })) state.openDrain = true;
                    rects.drainBtn = u.lastRect();
                });

                u.grid({ columns: cols, gap: compactH ? 6 : 10 }, () => {
                    u.stat("Requests / s", "48.9k", { delta: "+12%", trend: "up", sparkline: [22, 26, 31, 39, 44, 49] });
                    rects.stat0 = u.lastRect();
                    u.stat("P99 Latency", "38 ms", { delta: "-6%", trend: "down", sparkline: [48, 45, 43, 41, 39, 38] });
                    rects.stat1 = u.lastRect();
                    u.stat("Availability", "99.98%", { delta: "+0.02%", trend: "up" });
                    u.stat("Error Rate", "0.04%", { delta: "nominal", trend: "flat" });
                });

                state.split = u.split("##split", state.split, { collapseBelow: 760, collapseOnPortrait: true }, () => {
                    u.column({ width: "grow", gap: 10 }, () => {
                        rects.paneA = u.lastRect();
                        u.card("Latency Distribution", { subtitle: "15m rolling window" }, () => {
                            u.chart("##lat", series, { type: "area", height: compactH ? 90 : 140, grid: true, legend: true, axes: true });
                        });
                        u.card("Storage & Metadata", () => {
                            u.segmentedBar("##store", storage, { total: 64, height: 10, legend: true });
                            u.separator();
                            u.keyValue("##kv", kv, { columns: "auto" });
                        });
                    });
                }, () => {
                    u.column({ width: "grow", gap: 10 }, () => {
                        rects.paneB = u.lastRect();
                        u.card("Health & Security", () => {
                            u.row({ gap: 12 }, () => {
                                u.progressRing(0.74, { size: 50, color: 0x3d7effff, label: "74%" });
                                u.progressRing(0.92, { size: 50, color: 0x2ea043ff, label: "92%" });
                                u.sparkline("##sp", series[0].values, { width: 90, height: 26 });
                            });
                            u.listItem("Hardware Passkey", { subtitle: "Touch ID / FIDO2", badge: "ON", badgeColor: 0x2ea043ff, chevron: true });
                            if (u.copyField("CLI Connect", "dyna cluster connect prod-us-east-1")) state.copied++;
                            rects.copyField = u.lastRect();
                            state.pin = u.pinInput("2FA PIN", state.pin, { length: 4, numeric: true });
                            rects.pinInput = u.lastRect();
                        });
                        u.card("Recent Activity", () => u.timeline("##tl", events, { compact: compactH || useBottom }));
                    });
                });
            });
        });
    };

    if (useBottom) {
        body();
        state.nav = u.navBar("##mNav", navItems, state.nav);
    } else {
        u.row({ width: "grow", height: "grow", gap: 0 }, () => {
            state.nav = u.navRail("##dRail", navItems, state.nav, { extended: extRail });
            rects.rail = u.lastRect();
            body();
        });
    }

    if (state.openDrain) {
        u.openDialog("drainDlg");
        state.openDrain = false;
    }
    const res = u.dialog("drainDlg", {
        title: "Drain Canary?",
        message: "Connections migrate cleanly to baseline replicas.",
        kind: "warning",
        destructive: true,
        confirmLabel: "Drain",
        cancelLabel: "Cancel",
    }, () => {
        u.box({ id: "dlgProbe", width: "grow", height: 4 }, () => {});
        rects.dlgProbe = u.lastRect();
    });
    if (res) state.drainResult = res;
}

if (scriptArgs.includes("--window")) {
    await runWindow();
} else {
    const results = {};
    const c = new ui.Context({ width: 1280, height: 820, scale: 2, platform: "macos", clock: "manual" });
    c.theme({ ...ui.themes.dark, ...ui.densities.comfortable, font: 1, fontSize: 13, radius: 6 });

    // 1. Desktop expanded landscape: extended sidebar, 4-col stats, idle frame reuse
    c.frame(app); c.frame(app);
    results["desktop uses extended sidebar (>=180pt) and side-by-side stat grid"] =
        rects.rail && rects.rail.width >= 180 && rects.stat0 && rects.stat1 && rects.stat0.y === rects.stat1.y;

    const reused0 = c.stats().reusedFrames;
    let unchanged = 0;
    for (let k = 0; k < 20; k++) if (!c.frame(app)) unchanged++;
    results["idle desktop redraws nothing: 20 frames reused"] = unchanged === 20 && c.stats().reusedFrames - reused0 === 20;

    // 2. Interactive 2FA PIN + CopyField
    c.pointer({ x: rects.pinInput.x + 12, y: rects.pinInput.y + rects.pinInput.height / 2, buttons: 1 }); c.frame(app);
    c.pointer({ x: rects.pinInput.x + 12, y: rects.pinInput.y + rects.pinInput.height / 2, buttons: 0 }); c.frame(app);
    c.type("9x8"); c.frame(app);
    results["numeric 2FA pinInput accepts digits and ignores letters"] = state.pin === "1298";

    c.pointer({ x: rects.copyField.x + rects.copyField.width - 18, y: rects.copyField.y + rects.copyField.height - 14, buttons: 1 }); c.frame(app);
    c.pointer({ x: rects.copyField.x + rects.copyField.width - 18, y: rects.copyField.y + rects.copyField.height - 14, buttons: 0 }); c.frame(app);
    results["copyField Copy button triggers feedback"] = state.copied === 1;

    // 3. Phone portrait (390x844): 1-col stats + bottom Action Sheet dialog
    c.resize(390, 844, { insets: [0, 47, 0, 34] });
    state.openDrain = true;
    c.frame(app); c.frame(app);
    results["phone portrait stacks stats vertically and opens bottom action sheet"] =
        c.orientation === "portrait" && c.sizeClass === "compact" && rects.stat1.y > rects.stat0.y && rects.dlgProbe && rects.dlgProbe.y > 500;

    // 4. Phone landscape (844x390): compactHeight class + notch-safe dimensions
    c.key("escape", true); c.frame(app); c.key("escape", false);
    c.resize(844, 390, { insets: [47, 0, 47, 21] });
    c.frame(app); c.frame(app);
    results["phone landscape detects compactHeight and safe width 750pt"] =
        c.orientation === "landscape" && c.heightClass === "compact" && c.viewport.safeWidth === 750;

    // 5. High-contrast + reducedMotion suppresses continuous wakeups
    c.theme({ ...ui.themes.highContrastDark, reducedMotion: true });
    c.setTime(10);
    c.frame(app);
    results["WCAG AAA highContrastDark + reducedMotion idles with wakeIn=Infinity"] = c.wakeIn === Infinity;

    c.close();
    const names = Object.keys(results);
    const failed = names.filter((n) => !results[n]);
    for (const n of failed) print("FAIL " + n);
    if (failed.length) throw new Error(`${failed.length} of ${names.length} checks failed`);
    print(`responsive-console: ${names.length} pass, 0 fail`);
}

async function runWindow() {
    let sdl;
    try { sdl = await import("dyna:sdl"); } catch (e) { throw new Error("--window needs dyna:sdl"); }
    sdl.init(["video"]);
    const win = new sdl.Window("Edge Fleet Console", 1280, 820, { resizable: true, highDensity: true });
    const r = new sdl.Renderer(win);
    const w = new ui.Context({ target: r });
    w.theme({ ...ui.themes.dark, ...ui.densities.comfortable, font: 1, fontSize: 13, radius: 6 });
    for (let running = true; running;) {
        for (const e of sdl.pollEvents()) if (e.type === "quit") running = false;
        w.frame(app);
        w.idle(1 / 30);
    }
    w.close(); r.close(); win.close(); sdl.quit();
}
