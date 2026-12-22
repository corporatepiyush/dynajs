// tests/types/ui: compile-time contract of src/modules/ui/ui.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_term_probe.js.
import { Context, themes, densities } from "dyna:ui";
import type {
    DrawSurface, ChartSeries, CommandPaletteItem, GridOptions, Theme, ThemePatch, DensityPreset,
    Platform, Orientation, SizeClass, Viewport, ResponsiveMap, TimelineItem, KeyValueItem,
    KeyName, ButtonOptions, TextOptions, DialogResult, ListItemOptions, StatusDotOptions,
    AvatarGroupItem, ButtonGroupItem, PinInputOptions, SegmentedBarItem, CopyFieldOptions,
    SparklineOptions, TableResult, FrameStats, Geometry,
} from "dyna:ui";
import type { Renderer } from "dyna:sdl";
import type { Window } from "dyna:raylib";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

declare const renderer: Renderer;
declare const window: Window;
const ctx = new Context({ width: 10, height: 10 });
new Context({ target: renderer, present: false });
new Context({ target: window, clock: "manual" });
// @ts-expect-error a target that is neither a Renderer nor a Window is TypeError (C: ui-module.c attach refusal)
new Context({ target: {} });
assert<Eq<NonNullable<ConstructorParameters<typeof Context>[0]["target"]>, Renderer | Window>>();

const patch: ThemePatch = { success: 0x2ea043ff, warning: 0xd29922ff, info: 0x58a6ffff, reducedMotion: true };
ctx.theme(patch);
const curTheme: Theme = ctx.theme();
const hcDark: Readonly<ThemePatch> = themes.highContrastDark;
const hcLight: Readonly<ThemePatch> = themes.highContrastLight;
const comf: DensityPreset = densities.comfortable;
const ctxPlat = new Context({ width: 390, height: 844, platform: "ios" });
const plat: Platform = ctxPlat.platform;
const orient: Orientation = ctxPlat.orientation;
const sc: SizeClass = ctxPlat.sizeClass;
const hc: SizeClass = ctxPlat.heightClass;
const vp: Viewport = ctxPlat.viewport;
const cols: number | undefined = ctxPlat.responsive({ compactPortrait: 1, compactHeight: 2, medium: 2, expanded: 4, default: 1 } satisfies ResponsiveMap<number>);
const key: KeyName = "return";
ctxPlat.key(key, true, { super: true });
const st: FrameStats = ctx.stats();
const geo: Geometry = ctx.geometry();
void [curTheme, hcDark, hcLight, comf, plat, orient, sc, hc, vp, cols, st, geo];

const gridOpts: GridOptions = { columns: { minWidth: 180 }, gap: 8, shadow: 6 };
const series: readonly ChartSeries[] = [{ name: "cpu", values: new Float64Array([1, 2, 3]), color: 0x3d7effff }];
const items: readonly CommandPaletteItem[] = ["Open", { label: "Build", subtitle: "Compile", shortcut: "Ctrl+B", category: "Run" }];
const tlItems: readonly TimelineItem[] = [{ title: "Deploy", subtitle: "v2", time: "2m", kind: "success" }];
const kvItems: readonly KeyValueItem[] = [{ key: "Region", value: "us-east", badge: "LIVE", badgeColor: 0x2ea043ff }];
const avItems: readonly AvatarGroupItem[] = ["Ada Lovelace", { name: "Alan Turing", image: 1 }];
const bgItems: readonly ButtonGroupItem[] = [{ label: "1H", active: true }, "24H", { label: "7D", disabled: true }];
const segItems: readonly SegmentedBarItem[] = [{ label: "Code", value: 60 }, { label: "Docs", value: 40 }];
const btnOpts: ButtonOptions = { variant: "primary", disabled: false, loading: false, width: "grow" };
const txtOpts: TextOptions = { variant: "title", align: "center", wrap: true };
const liOpts: ListItemOptions = { subtitle: "Sub", avatar: "Ada", trailing: "Pro", badge: "NEW", chevron: true };
const sdOpts: StatusDotOptions = { kind: "online", pulse: true, size: 8 };
const pinOpts: PinInputOptions = { length: 6, numeric: true, mask: false };
const cpOpts: CopyFieldOptions = { masked: false, width: "grow", buttonLabel: "Copy", copiedLabel: "Done" };
const spOpts: SparklineOptions = { width: 100, height: 24, fill: true };

ctx.frame((u) => {
    u.grid(gridOpts, () => {
        u.stat("Requests", "42k", { delta: "+12%", trend: "up", sparkline: [1, 2, 3], shadow: 4 });
        const keep: boolean = u.alert("OK", "Healthy", { kind: "success", closable: true, width: "grow" });
        void keep;
    });
    const clicked: boolean = u.button("Save", btnOpts);
    u.text("Heading", txtOpts);
    const navIdx: number = u.navRail("nav", ["Home", "Settings"], 0, { extended: true });
    const sp: number = u.split("sp", 0.3, { collapseBelow: 640, collapseOnPortrait: true }, () => u.label("a"), () => u.label("b"));
    u.openDialog("d");
    const dRes: DialogResult = u.dialog("d", { title: "Delete", message: "Sure?", destructive: true, confirmLabel: "Delete", cancelLabel: "Keep" }, () => u.label("info"));
    const cta: boolean = u.emptyState("No Data", "Try again", { action: "Retry", icon: "offline", width: "grow" });
    u.timeline("tl", tlItems, { compact: true });
    u.keyValue("kv", kvItems, { columns: "auto" });
    u.progressRing(0.75, { size: 48, thickness: 5, color: 0x3d7effff, label: "75%" });
    u.kbd("Mod+Shift+K");
    const liHit: boolean = u.listItem("Account", liOpts);
    u.statusDot("Online", sdOpts);
    u.avatarGroup(avItems, { max: 3, size: 28 });
    const bgIdx: number = u.buttonGroup("Range", bgItems, { vertical: false, width: "fit" });
    const pin: string = u.pinInput("Code", "123", pinOpts);
    u.segmentedBar("Storage", segItems, { total: 100, legend: true });
    const copied: boolean = u.copyField("Token", "dyna_123", cpOpts);
    u.sparkline("Trend", [1, 3, 2, 4], spOpts);
    const tbl: TableResult = u.table("T", { columns: [{ name: "A" }], rows: 1, cell: () => "x" });
    u.chart("Metrics", series, { type: "area", height: 140, grid: true, legend: true, axes: true, hover: true });
    const gVal: number = u.gauge("Load", 40, 0, 100, { unit: "%", warning: 70, error: 90, interactive: true });
    const col: number = u.colorPicker("Accent", 0x3d7effff, { alpha: true, swatches: [0x3d7effff] });
    const picked: number[] = u.multiSelect("Tags", ["a", "b"], [0], { search: true, placeholder: "Choose" });
    u.openCommandPalette("cmd");
    const cmdIdx: number = u.commandPalette("cmd", items, { placeholder: "Run...", maxVisible: 6 });
    u.button("Trigger");
    u.openPopover("pop");
    const popOpen: boolean = u.popover("pop", { placement: "bottom", width: 180 }, () => u.label("Hi"));
    const line: number = u.codeView("src", "const a = 1;\n", { rows: 6, lineNumbers: true, highlightLine: 0, selectedLine: -1 });
    u.canvas("draw", { width: "grow", height: 120, fill: 0x15181bff, radius: 6, shadow: 4 }, (s: DrawSurface) => {
        s.rect(0, 0, s.width, s.height, 0x202428ff, 4);
        s.strokeRect(4, 4, 20, 20, 0x3d7effff, 2, 2);
        s.circle(30, 30, 10, 0x2ea043ff);
        s.strokeCircle(50, 30, 10, 0xd29922ff, 2);
        s.arc(70, 30, 10, 0, 3.14, 0xf85149ff, 2);
        s.line(0, 0, 10, 10, 0xffffffff, 1);
        s.polyline([[0, 0], [10, 10]], 0xffffffff, 1);
        s.polygon([[0, 0], [10, 0], [5, 10]], 0x3d7effff);
        s.text(4, 4, "hi", 0xffffffff, 12);
    });
    void [clicked, navIdx, sp, dRes, cta, liHit, bgIdx, pin, copied, tbl, gVal, col, picked, cmdIdx, popOpen, line];
});
assert<Eq<Theme["success"], number>>();
assert<Eq<Theme["reducedMotion"], boolean>>();
assert<Eq<typeof curTheme, Theme>>();
// @ts-expect-error invalid KeyName rejected by concrete union (C: ui-module.c uib_key RangeError)
ctxPlat.key("bogus");
