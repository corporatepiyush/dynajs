// Usage: tools/android/build-apk.sh run tools/android/demo.js   (default app for Android APK & iOS .app; needs dyna:ui and dyna:sdl)
// Responsive cross-platform demo adapting seamlessly across mobile portrait, mobile landscape, tablet, and desktop:
// - Compact portrait phone: appBar + bottom navBar + FAB + 2-col card grid + full-width list/settings (exact smoke-test geometry)
// - Mobile landscape & tablet portrait: compact left navRail + 2/3-col responsive grid + Contacts split view
// - Tablet landscape & desktop: extended sidebar navRail + 3-col responsive grid + master-detail Contacts + structured Settings
// Its log (build-apk.sh log / build-ios.sh log) names every state change so automated smoke drivers can verify each tap.
import * as ui from "dyna:ui";
import * as sdl from "dyna:sdl";

sdl.init(["video"]);
const win = new sdl.Window("dynajs", 1080, 2400, { resizable: true, highDensity: true });
const r = new sdl.Renderer(win);
const c = new ui.Context({ target: r, touch: "auto" });
c.theme({ font: 1, radius: 8 });

const NAV = ["Home", "Contacts", "Settings"];
const FILTERS = ["New", "Unread", "Starred", "Shared"];
const CARDS = [
    ["Fleet Health", "All edge workers nominal across 3 regions."],
    ["Deployments", "Canary v2.9 promoted with zero rollbacks."],
    ["Sync Queue", "Offline writes drain cleanly on reconnect."],
    ["Touch Engine", "60fps inertial fling with safe-area insets."],
    ["GPU Pipeline", "Indexed VBO+EBO caching across desktop & mobile."],
    ["Security", "Passkey sign-in and hardware-backed tokens."],
];
const state = { nav: 0, filters: [true, false, false, true], wifi: true, bt: false, vol: 0.6, sel: -1, rating: 3, toasts: 0, sheet: 0, name: "", calls: 0, split: 0.42 };
const items = Array.from({ length: 200 }, (_, i) => `Contact ${i}`);

function renderHome(u, cols, compactH) {
    u.wrap(() => FILTERS.forEach((f, i) => { state.filters[i] = u.chip(f, state.filters[i]); }));
    u.grid({ columns: cols, gap: compactH ? 8 : 10 }, () => {
        for (let i = 0; i < CARDS.length; i++)
            u.card(CARDS[i][0], () => {
                u.text(CARDS[i][1], { wrap: true, color: 0xb0b8c4ff });
                if (u.button("Open##" + i)) { state.sheet++; u.openSheet("detail"); }
            });
    });
    state.rating = u.rating("Rate", state.rating);
}

function renderContacts(u, useSplit) {
    if (!useSplit) {
        state.sel = u.list("Contacts", items, state.sel, { rows: 12 });
        u.contextMenu("cm", () => { if (u.menuItem("Call")) { state.calls++; u.toast("Calling..."); } });
        return;
    }
    state.split = u.split("##contactsSplit", state.split, () => {
        state.sel = u.list("Contacts", items, state.sel, { rows: 14 });
        u.contextMenu("cm", () => { if (u.menuItem("Call")) { state.calls++; u.toast("Calling..."); } });
    }, () => {
        const idx = state.sel >= 0 ? state.sel : 0;
        u.card(items[idx], { subtitle: state.sel >= 0 ? "Selected contact" : "Tap any contact on the left" }, () => {
            u.row({ gap: 10 }, () => {
                u.avatar(items[idx], { size: 42 });
                u.column({ gap: 2 }, () => {
                    u.text(items[idx], { variant: "subtitle" });
                    u.statusDot("Available", { kind: "online" });
                });
            });
            u.separator();
            u.keyValue("##cmeta", [
                { key: "Email", value: `contact${idx}@dynajs.dev` },
                { key: "Region", value: ["US-East", "EU-West", "AP-South"][idx % 3] },
            ], { columns: 2 });
            u.row({ gap: 8 }, () => {
                if (u.button("Call", { variant: "primary" })) { state.calls++; u.toast("Calling " + items[idx]); }
                if (u.button("Details")) { state.sheet++; u.openSheet("detail"); }
            });
        });
    });
}

function renderSettings(u, wide) {
    if (!wide) {
        u.group("Connectivity", () => { state.wifi = u.switch("Wi-Fi", state.wifi); state.bt = u.switch("Bluetooth", state.bt); });
        state.vol = Math.round(u.slider("Volume", state.vol, 0, 1) * 100) / 100;
        state.name = u.textField("Name", state.name);
        return;
    }
    u.grid({ columns: 2, gap: 12 }, () => {
        u.card("Connectivity", { subtitle: "Wireless radios" }, () => {
            state.wifi = u.switch("Wi-Fi", state.wifi);
            state.bt = u.switch("Bluetooth", state.bt);
        });
        u.card("Audio & Profile", { subtitle: "Device preferences" }, () => {
            state.vol = Math.round(u.slider("Volume", state.vol, 0, 1) * 100) / 100;
            state.name = u.textField("Name", state.name, { hint: "Display name" });
        });
    });
}

function app(u) {
    const vp = u.viewport;
    const useBottom = vp.sizeClass === "compact" && vp.orientation === "portrait";
    const compactH = vp.heightClass === "compact";
    const extRail = vp.sizeClass === "expanded" && !compactH;
    const cols = u.responsive({ compactPortrait: 2, compactHeight: 3, medium: 2, expanded: 3, default: 2 });
    const wide = vp.sizeClass !== "compact";

    if (useBottom) {
        u.appBar(NAV[state.nav], () => { if (u.button("Menu")) u.openDrawer("nav"); });
        if (state.nav === 0) renderHome(u, cols, false);
        else if (state.nav === 1) renderContacts(u, false);
        else renderSettings(u, false);
        state.nav = u.navBar("tabs", NAV, state.nav);
    } else {
        u.row({ width: "grow", height: "grow", gap: 0 }, () => {
            state.nav = u.navRail("tabs", NAV, state.nav, { extended: extRail });
            u.panel("##body", () => {
                u.column({ width: "grow", padding: compactH ? 8 : 14, gap: compactH ? 8 : 12 }, () => {
                    u.row({ width: "grow", gap: 8 }, () => {
                        u.column({ width: "grow", gap: 2 }, () => {
                            u.text(NAV[state.nav], { variant: compactH ? "subtitle" : "title" });
                            u.statusDot(`${vp.platform.toUpperCase()} ${Math.round(vp.width)}x${Math.round(vp.height)} ${vp.sizeClass}`, { kind: "online" });
                        });
                        if (u.button("Menu")) u.openDrawer("nav");
                    });
                    if (state.nav === 0) renderHome(u, cols, compactH);
                    else if (state.nav === 1) renderContacts(u, wide);
                    else renderSettings(u, wide);
                });
            });
        });
    }

    u.sheet("detail", () => {
        u.heading("Details");
        u.text("Responsive dyna:ui card detail sheet adapting to safe areas.", { wrap: true });
        if (u.button("Close")) u.closePopup();
    });
    u.drawer("nav", () => NAV.forEach((n, i) => { if (u.selectable(n, state.nav === i)) { state.nav = i; u.closePopup(); } }));
    if (u.fab("##add")) { state.toasts++; u.toast("New item"); }
}

let running = true, frames = 0, last = "", size = "";
while (running) {
    for (const e of sdl.pollEvents()) if (e.type === "quit") running = false;
    if (c.frame(app)) frames++;
    const sz = `${c.width}x${c.height} pt ${c.pixelWidth}x${c.pixelHeight} px scale ${c.scale} ${c.sizeClass} insets ${c.insets.map((v) => v.toFixed(2)).join(",")}`;
    if (sz !== size) { print("screen", sz); size = sz; }
    const s = JSON.stringify(state);
    if (s !== last) { print("state", s, "frames", frames); last = s; }
    c.idle(1);
}
c.close();
r.close();
win.close();
