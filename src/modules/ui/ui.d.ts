/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:ui
/** dyna:ui — native immediate-mode/retained UI layout, 103 unified components and SIMD/GPU rendering. */
declare module "dyna:ui" {
    /** RGBA colour encoded as 0xRRGGBBAA. */
    type Color = number;
    /** Percentage length relative to the parent's inner box. */
    type PercentSize = `${number}%`;
    /** Length in logical points, "fit", "grow", "N%", or weighted grow `{ grow }`. */
    type Size = number | "fit" | "grow" | PercentSize | { readonly grow: number };
    type Rect = RectLike;
    type Align = "start" | "center" | "end";
    type ScrollMode = boolean | "x" | "y" | "both";
    type FloatMode = "parent" | "popup" | "screen" | "safe";
    type Padding = number | readonly [number, number] | readonly [number, number, number, number];
    /** Safe-area insets in logical points: [left, top, right, bottom]. */
    type Insets = readonly [number, number, number, number];
    type Point2D = readonly [number, number];
    type PointerKind = "mouse" | "touch" | "pen";
    type ClockMode = "monotonic" | "manual";
    /** Supported logical key names for Context#key(). */
    type KeyName = "left" | "right" | "up" | "down" | "home" | "end" | "backspace" | "delete" | "return" | "tab" | "escape" | "pageup" | "pagedown" | "space" | "a" | "c" | "v" | "x" | "y" | "z";
    type Platform = "macos" | "windows" | "linux" | "ios" | "android";
    type Orientation = "portrait" | "landscape";
    type SizeClass = "compact" | "medium" | "expanded";
    type ButtonVariant = "default" | "primary" | "ghost" | "danger";
    type TextVariant = "body" | "caption" | "title" | "subtitle" | "mono";
    type AlertKind = "info" | "success" | "warning" | "error";
    type StatusKind = "online" | "busy" | "away" | "offline" | "info" | "warning" | "error";
    type TrendDirection = "up" | "down" | "flat";
    type ChartType = "line" | "area" | "bar" | "scatter";
    type PopoverPlacement = "bottom" | "top" | "left" | "right";
    type EmptyStateIcon = "inbox" | "search" | "error" | "offline" | "folder";
    type DrawerSide = "left" | "right";
    type DialogResult = "confirm" | "cancel" | null;
    type DragPayload = string | number;
    type ContextCallback = (ui: Context) => void;
    /** Layout and style of a container; lengths are logical points multiplied by Context#scale. */
    interface BoxOptions {
        width?: Size; height?: Size; minWidth?: number; maxWidth?: number; minHeight?: number; maxHeight?: number;
        padding?: Padding;
        gap?: number;
        alignX?: Align; alignY?: Align;
        /** Clips and scrolls children (wheel, touch drag, scrollbar); requires `id`. */
        scroll?: ScrollMode;
        /** Wraps children onto further lines when they exceed available width. */
        wrap?: boolean;
        fill?: Color; border?: Color; borderWidth?: number; radius?: number;
        /** Soft drop-shadow blur radius in logical points (0..128). */
        shadow?: number;
        /** Keys retained container state (scroll offset) and scopes descendant widget ids. */
        id?: string;
        /** Removes box from flow: "parent", "popup", "screen", or "safe". */
        float?: FloatMode; x?: number; y?: number;
        /** Stacking order among floating boxes; equal values keep declaration order. */
        z?: number;
    }
    /** Theme metrics (logical points) and palette colours (0xRRGGBBAA). */
    interface Theme {
        /** Font index: -1 auto-picks ProggyClean at 13px else Inter; 0 ProggyClean, 1 Inter, 2+ loadFont(). */
        font: number; fontSize: number; padX: number; padY: number; spacing: number; windowPad: number; indent: number; radius: number;
        borderWidth: number; labelWidth: number; scrollbarWidth: number;
        /** Minimum interactive target height (44pt for touch, 32pt comfortable, 0 compact). */
        minTarget: number;
        dragSlop: number;
        longPress: number;
        textScale: number;
        text: Color; textDim: Color; onAccent: Color; bg: Color; panel: Color; frame: Color; frameHot: Color; frameActive: Color; button: Color;
        buttonHot: Color; buttonActive: Color; accent: Color; accentHot: Color; border: Color; title: Color; titleActive: Color; selection: Color;
        popup: Color; shade: Color; tooltip: Color; link: Color; scrollbar: Color; scrollbarHot: Color;
        error: Color; success: Color; warning: Color; info: Color;
        /** Disables continuous animations and touch scroll fling when true. */
        reducedMotion: boolean;
    }
    type ThemePatch = Partial<Theme>;
    /** Density metrics patch applied via Context#theme(). */
    type DensityPreset = Readonly<Pick<Theme, "minTarget" | "padX" | "padY" | "spacing">>;
    /** Snapshot of logical/pixel viewport dimensions, orientation, size classes and host platform. */
    interface Viewport {
        readonly width: number; readonly height: number; readonly safeWidth: number; readonly safeHeight: number;
        readonly pixelWidth: number; readonly pixelHeight: number; readonly scale: number;
        readonly sizeClass: SizeClass; readonly heightClass: SizeClass; readonly orientation: Orientation;
        readonly isTouch: boolean; readonly platform: Platform; readonly insets: [number, number, number, number];
    }
    /** Breakpoint map for Context#responsive(); most specific orientation/size match wins. */
    interface ResponsiveMap<T> {
        compactPortrait?: T; compactLandscape?: T; mediumPortrait?: T; mediumLandscape?: T;
        expandedPortrait?: T; expandedLandscape?: T; compactHeight?: T;
        compact?: T; medium?: T; expanded?: T; portrait?: T; landscape?: T; default?: T;
    }
    /** Options for constructing a Context (offscreen software buffer or SDL3/raylib GPU target). */
    interface ContextOptions {
        width?: number; height?: number; scale?: number; insets?: Insets;
        touch?: boolean | "auto";
        target?: import("dyna:sdl").Renderer | import("dyna:raylib").Window;
        present?: boolean; clock?: ClockMode; clear?: Color; platform?: Platform;
    }
    interface ResizeOptions { scale?: number; insets?: Insets; }
    interface PointerState { x?: number; y?: number; buttons?: number; wheelX?: number; wheelY?: number; time?: number; kind?: PointerKind; }
    interface KeyModifiers { shift?: boolean; ctrl?: boolean; alt?: boolean; super?: boolean; }
    interface FrameStats {
        readonly elements: number; readonly textBytes: number; readonly commands: number; readonly glyphQuads: number;
        readonly vertices: number; readonly hitBoxes: number; readonly textRuns: number; readonly runRecords: number;
        readonly glyphs: number; readonly atlasHeight: number; readonly frames: number; readonly reusedFrames: number;
    }
    interface AtlasView { readonly width: number; readonly height: number; readonly version: number; readonly alpha: Uint8Array; }
    interface GeometryBatch { readonly texture: "atlas" | number; readonly first: number; readonly count: number; readonly clip: Rect; }
    interface Geometry {
        /** 8 floats per vertex in device pixels: x, y, r, g, b, a (0..1), u, v. */
        readonly vertices: Float32Array;
        readonly indices: Uint32Array;
        readonly batches: GeometryBatch[];
    }
    type GridColumns = number | { readonly minWidth: number };
    /** Grid layout options: fixed column count (1..64) or responsive auto-fit by minWidth. */
    interface GridOptions {
        columns?: GridColumns; gap?: number; rowGap?: number; colGap?: number;
        padding?: Padding;
        width?: Size; height?: Size; minWidth?: number; maxWidth?: number; minHeight?: number; maxHeight?: number;
        alignX?: Align; alignY?: Align;
        fill?: Color; border?: Color; borderWidth?: number; radius?: number; shadow?: number; id?: string;
    }
    interface FieldNoteOptions { error?: string; help?: string; }
    interface TextOptions { color?: Color; wrap?: boolean; variant?: TextVariant; align?: Align; }
    interface AvatarOptions { image?: number; size?: number; }
    interface ButtonOptions { variant?: ButtonVariant; disabled?: boolean; loading?: boolean; icon?: number; width?: Size; }
    interface RadioOptions { horizontal?: boolean; }
    interface ComboOptions extends FieldNoteOptions { search?: boolean; width?: number; }
    interface SliderOptions { step?: number; decimals?: number; vertical?: boolean; length?: number; }
    interface RangeOptions { step?: number; decimals?: number; }
    interface DragOptions { speed?: number; min?: number; max?: number; decimals?: number; }
    interface SpinOptions { step?: number; min?: number; max?: number; decimals?: number; }
    interface TextFieldOptions extends FieldNoteOptions { hint?: string; maxLength?: number; width?: number; password?: boolean; readOnly?: boolean; }
    interface TextAreaOptions extends FieldNoteOptions { hint?: string; maxLength?: number; width?: number; rows?: number; readOnly?: boolean; }
    interface SearchOptions extends FieldNoteOptions { hint?: string; width?: number; }
    interface AutocompleteOptions extends FieldNoteOptions { hint?: string; width?: number; }
    interface TimeValue { hour: number; minute: number; }
    interface TimePickerOptions extends FieldNoteOptions { step?: number; h12?: boolean; }
    interface TagInputOptions extends FieldNoteOptions { hint?: string; }
    interface RatingOptions { max?: number; }
    interface DateValue { year: number; month: number; day: number; }
    interface DatePickerOptions { firstDay?: number; }
    interface ListOptions { rows?: number; follow?: boolean; }
    interface TableColumn { name: string; width?: number; }
    interface TableSort { column?: number; descending?: boolean; }
    interface TableOptions {
        columns: readonly TableColumn[]; rows: number; cell: (row: number, column: number) => string;
        visibleRows?: number; selected?: number; selectedColumn?: number; edit?: string; sort?: TableSort;
    }
    interface TableResult {
        readonly selected: number; readonly column: number; readonly sortColumn: number; readonly descending: boolean;
        readonly activated: boolean; readonly edit: string | undefined; readonly committed: boolean; readonly cancelled: boolean;
    }
    interface PlotOptions { min?: number; max?: number; height?: number; }
    interface CardOptions { width?: number; height?: number | "grow"; subtitle?: string; }
    interface PanelOptions { width?: number; height?: number; border?: boolean; }
    interface TreeOptions { open?: boolean; leaf?: boolean; }
    interface WindowOptions { x?: number; y?: number; width?: number; height?: number; closable?: boolean; collapsible?: boolean; resizable?: boolean; fixed?: boolean; }
    interface SplitOptions { vertical?: boolean; collapseBelow?: number; collapseOnPortrait?: boolean; }
    interface ModalOptions { width?: number; }
    interface DrawerOptions { side?: DrawerSide; width?: number; }
    interface TooltipOptions { delay?: number; }
    interface ToastOptions { duration?: number; }
    interface FabOptions { icon?: number; }
    type NavItem = string | { readonly label: string; readonly icon?: number };
    interface NavRailOptions { extended?: boolean; }
    interface DragSourceOptions { label?: string; }
    interface MenuItemOptions { shortcut?: string; checked?: boolean; enabled?: boolean; }
    interface AlertOptions { kind?: AlertKind; closable?: boolean; width?: Size; }
    interface StatOptions { delta?: string; trend?: TrendDirection; sparkline?: ArrayLike<number>; color?: Color; width?: number; shadow?: number; }
    interface ChartSeries { name: string; values: ArrayLike<number>; color?: Color; }
    interface ChartOptions { type?: ChartType; min?: number; max?: number; height?: number; grid?: boolean; legend?: boolean; axes?: boolean; hover?: boolean; }
    interface GaugeOptions { unit?: string; size?: number; thickness?: number; color?: Color; warning?: number; error?: number; decimals?: number; interactive?: boolean; }
    interface ColorPickerOptions { alpha?: boolean; swatches?: readonly Color[]; width?: number; }
    interface MultiSelectOptions extends FieldNoteOptions { placeholder?: string; search?: boolean; width?: number; }
    type CommandPaletteItem = string | { readonly label: string; readonly subtitle?: string; readonly shortcut?: string; readonly category?: string };
    interface CommandPaletteOptions { placeholder?: string; width?: number; maxVisible?: number; }
    interface PopoverOptions { placement?: PopoverPlacement; width?: number; }
    interface CodeViewOptions { rows?: number; lineNumbers?: boolean; highlightLine?: number; selectedLine?: number; follow?: boolean; }
    interface CanvasOptions { width?: Size; height?: Size; fill?: Color; border?: Color; borderWidth?: number; radius?: number; shadow?: number; }
    interface DialogOptions { title?: string; message?: string; kind?: AlertKind; confirmLabel?: string; cancelLabel?: string; destructive?: boolean; width?: number; }
    interface EmptyStateOptions { action?: string; icon?: EmptyStateIcon; width?: Size; }
    interface TimelineItem { title: string; subtitle?: string; time?: string; kind?: AlertKind; }
    interface TimelineOptions { compact?: boolean; }
    interface KeyValueItem { key: string; value: string; badge?: string; badgeColor?: Color; }
    interface KeyValueOptions { columns?: number | "auto"; }
    interface ProgressRingOptions { size?: number; thickness?: number; color?: Color; label?: string; }
    interface ListItemOptions { subtitle?: string; icon?: number; avatar?: string; trailing?: string; badge?: string; badgeColor?: Color; chevron?: boolean; selected?: boolean; disabled?: boolean; width?: Size; }
    interface StatusDotOptions { kind?: StatusKind; color?: Color; pulse?: boolean; size?: number; }
    type AvatarGroupItem = string | { readonly name: string; readonly image?: number };
    interface AvatarGroupOptions { max?: number; size?: number; }
    type ButtonGroupItem = string | { readonly label?: string; readonly icon?: number; readonly active?: boolean; readonly disabled?: boolean };
    interface ButtonGroupOptions { vertical?: boolean; width?: Size; }
    interface PinInputOptions extends FieldNoteOptions { length?: number; mask?: boolean; numeric?: boolean; }
    interface SegmentedBarItem { label: string; value: number; color?: Color; }
    interface SegmentedBarOptions { height?: number; legend?: boolean; total?: number; width?: Size; }
    interface CopyFieldOptions { masked?: boolean; width?: Size; buttonLabel?: string; copiedLabel?: string; }
    interface SparklineOptions { width?: number; height?: number; color?: Color; fill?: boolean; min?: number; max?: number; }
    /** Immediate 2D vector surface passed to canvas(); coordinates are in logical points. */
    interface DrawSurface {
        readonly width: number;
        readonly height: number;
        rect(x: number, y: number, width: number, height: number, color: Color, radius?: number): void;
        strokeRect(x: number, y: number, width: number, height: number, color: Color, lineWidth?: number, radius?: number): void;
        circle(cx: number, cy: number, radius: number, color: Color): void;
        strokeCircle(cx: number, cy: number, radius: number, color: Color, lineWidth?: number): void;
        arc(cx: number, cy: number, radius: number, startAngle: number, endAngle: number, color: Color, lineWidth?: number): void;
        line(x0: number, y0: number, x1: number, y1: number, color: Color, lineWidth?: number): void;
        polyline(points: readonly Point2D[], color: Color, lineWidth?: number): void;
        /** Draws a filled convex or star-shaped fan polygon (3..258 vertices). */
        polygon(points: readonly Point2D[], color: Color): void;
        text(x: number, y: number, text: string, color: Color, size?: number): void;
    }
    /** Colour palettes for theme(): dark, light, and WCAG AAA highContrastDark / highContrastLight. */
    const themes: {
        readonly dark: Readonly<ThemePatch>;
        readonly light: Readonly<ThemePatch>;
        readonly highContrastDark: Readonly<ThemePatch>;
        readonly highContrastLight: Readonly<ThemePatch>;
    };
    /** Metric presets for theme(): compact (mouse), comfortable (desktop/tablet), and touch (44pt). */
    const densities: {
        readonly compact: DensityPreset;
        readonly comfortable: DensityPreset;
        readonly touch: DensityPreset;
    };
    /** Immediate-mode/retained UI context providing 103 unified cross-platform components. */
    class Context implements DynResource {
        constructor(opts: ContextOptions);
        /** Declares a frame via fn(this), lays out, and draws on target only when visible state changed. */
        frame(fn: ContextCallback): boolean;
        /** Blocks until input or next scheduled animation wake (at most seconds). */
        idle(seconds?: number): number;
        /** Software-rasterised RGBA buffer in device pixels (pixelWidth * pixelHeight * 4 bytes). */
        pixels(): Uint8Array;
        /** Rasterises into caller-owned RGBA buffer without allocating; returns target. */
        pixelsInto(target: Uint8Array): Uint8Array;
        /** Tessellated vertex/index/batch geometry for GPU renderers. */
        geometry(): Geometry;
        /** Logical bounding box of the preceding widget/container, or null. */
        lastRect(): Rect | null;
        /** Logical bounding box of item `item` (or table cell at `column`; item -1 is header), or null. */
        lastRect(item: number, column?: number): Rect | null;
        /** Per-frame element/command/quad/vertex/glyph/atlas counters and frame reuse totals. */
        stats(): FrameStats;
        /** Glyph atlas view: 1 alpha byte per texel for "atlas" geometry batches. */
        atlas(): AtlasView;
        /** Resizes a targetless Context (logical size plus optional scale and safe-area insets). */
        resize(width: number, height: number, opts?: ResizeOptions): void;
        /** Reads a snapshot of the active theme. */
        theme(): Theme;
        /** Merges values into the active theme (must be called between frames). */
        theme(values: ThemePatch): void;
        /** Loads a trusted TrueType/OpenType font from a path or bytes; returns its font index. */
        loadFont(source: string | Uint8Array): number;
        /** Registers RGBA pixels (width * height * 4 bytes) and returns an image handle. */
        addImage(rgba: Uint8Array, width: number, height: number): number;
        updateImage(handle: number, rgba: Uint8Array): void;
        removeImage(handle: number): void;
        /** Injects synthetic pointer input in logical points (buttons: 1 left, 2 right, 4 middle). */
        pointer(state: PointerState): void;
        /** Injects a synthetic key edge with optional modifier flags. */
        key(name: KeyName, down?: boolean, mods?: KeyModifiers): void;
        /** Injects committed UTF-8 text input. */
        type(text: string): void;
        /** Sets active IME composition text at the focused field caret. */
        composition(text: string, cursor?: number): void;
        /** Sets the clock in seconds for `{ clock: "manual" }` contexts. */
        setTime(seconds: number): void;
        readonly width: number;
        readonly height: number;
        readonly pixelWidth: number;
        readonly pixelHeight: number;
        readonly scale: number;
        /** "compact" (< 600pt), "medium" (< 840pt), else "expanded". */
        readonly sizeClass: SizeClass;
        /** "portrait" when height > width, else "landscape". */
        readonly orientation: Orientation;
        /** "compact" (< 480pt, landscape phone), "medium" (< 900pt), else "expanded". */
        readonly heightClass: SizeClass;
        readonly platform: Platform;
        readonly viewport: Viewport;
        /** Selects the most specific value matching the current viewport size class and orientation. */
        responsive<T>(map: ResponsiveMap<T>): T | undefined;
        readonly insets: [number, number, number, number];
        /** Seconds until next timed redraw (Infinity when idle). */
        readonly wakeIn: number;
        readonly textInput: Rect | null;
        readonly submitted: boolean;
        readonly editing: boolean;
        readonly activated: number;
        readonly dragging: DragPayload | null;
        /** Horizontal flex container (vertically centred by default). */
        row(fn: ContextCallback): void;
        row(opts: BoxOptions, fn: ContextCallback): void;
        /** Vertical flex container. */
        column(fn: ContextCallback): void;
        column(opts: BoxOptions, fn: ContextCallback): void;
        /** Column container without default gap or cross-axis alignment. */
        box(fn: ContextCallback): void;
        box(opts: BoxOptions, fn: ContextCallback): void;
        /** Wrapping horizontal container (chips, cards, toolbars). */
        wrap(fn: ContextCallback): void;
        wrap(opts: BoxOptions, fn: ContextCallback): void;
        /** Equal-width column grid (fixed columns or responsive minWidth auto-fit). */
        grid(fn: ContextCallback): void;
        grid(opts: GridOptions, fn: ContextCallback): void;
        /** Scopes descendant widget ids under key. */
        id(key: string | number, fn: ContextCallback): void;
        /** Empty spacer; omitted length grows to consume free space. */
        spacer(width?: number, height?: number): void;
        label(text: string): void;
        text(text: string, opts?: TextOptions): void;
        heading(text: string): void;
        bullet(text: string): void;
        separator(title?: string): void;
        link(text: string): boolean;
        badge(text: string, color?: Color): void;
        image(handle: number, width?: number, height?: number, tint?: Color, radius?: number): void;
        progress(fraction: number, width?: number): void;
        /** Animated busy spinner; static with no wakeup when theme.reducedMotion is true. */
        spinner(size?: number): void;
        skeleton(width?: number, height?: number): void;
        avatar(name: string, opts?: AvatarOptions): void;
        /** Overlapping circular avatar stack with "+N" overflow pill. */
        avatarGroup(items: readonly AvatarGroupItem[], opts?: AvatarGroupOptions): void;
        /** Live status indicator dot and label; pulsing respects theme.reducedMotion. */
        statusDot(label: string, opts?: StatusDotOptions): void;
        /** Structured clickable row with leading avatar/icon, title/subtitle, trailing text, badge and chevron. */
        listItem(title: string, opts?: ListItemOptions): boolean;
        /** Button with semantic variants, disabled/loading states, icon and width sizing. */
        button(label: string, opts?: ButtonOptions): boolean;
        /** Connected horizontal or vertical strip of buttons; returns clicked index or -1. */
        buttonGroup(label: string, items: readonly ButtonGroupItem[], opts?: ButtonGroupOptions): number;
        iconButton(label: string, image: number, size?: number): boolean;
        toggle(label: string, on: boolean): boolean;
        checkbox(label: string, checked: boolean): boolean;
        switch(label: string, on: boolean): boolean;
        selectable(label: string, selected: boolean): boolean;
        chip(label: string, selected: boolean): boolean;
        radio(label: string, items: readonly string[], selected: number, opts?: RadioOptions): number;
        segmented(label: string, items: readonly string[], selected: number): number;
        tabs(label: string, items: readonly string[], selected: number): number;
        combo(label: string, items: readonly string[], selected: number, opts?: ComboOptions): number;
        multiSelect(label: string, items: readonly string[], selected: readonly number[], opts?: MultiSelectOptions): number[];
        slider(label: string, value: number, min: number, max: number, opts?: SliderOptions): number;
        range(label: string, value: readonly [number, number], min: number, max: number, opts?: RangeOptions): [number, number];
        drag(label: string, value: number, opts?: DragOptions): number;
        spin(label: string, value: number, opts?: SpinOptions): number;
        textField(label: string, text: string, opts?: TextFieldOptions): string;
        textArea(label: string, text: string, opts?: TextAreaOptions): string;
        search(label: string, text: string, opts?: SearchOptions): string;
        autocomplete(label: string, text: string, suggestions: readonly string[], opts?: AutocompleteOptions): string;
        /** Segmented OTP / verification code input with auto-advance, paste and Backspace retreat. */
        pinInput(label: string, value: string, opts?: PinInputOptions): string;
        /** Monospace read-only token/command box with attached Copy button and timed confirmation. */
        copyField(label: string, value: string, opts?: CopyFieldOptions): boolean;
        timePicker(label: string, time: Readonly<TimeValue>, opts?: TimePickerOptions): TimeValue;
        tagInput(label: string, tags: readonly string[], opts?: TagInputOptions): string[];
        color(label: string, rgba: Color): Color;
        colorPicker(label: string, rgba: Color, opts?: ColorPickerOptions): Color;
        rating(label: string, value: number, opts?: RatingOptions): number;
        datePicker(label: string, date: Readonly<DateValue>, opts?: DatePickerOptions): DateValue;
        pagination(label: string, page: number, pages: number): number;
        breadcrumbs(label: string, items: readonly string[]): number;
        stepper(label: string, items: readonly string[], current: number): number;
        list(label: string, items: readonly string[], selected: number, opts?: ListOptions): number;
        log(label: string, lines: readonly string[], opts?: ListOptions): void;
        table(label: string, opts: TableOptions): TableResult;
        plot(label: string, values: ArrayLike<number>, opts?: PlotOptions): void;
        bars(label: string, values: ArrayLike<number>, opts?: PlotOptions): void;
        /** Compact inline trend sparkline (decimated for large typed arrays). */
        sparkline(label: string, values: ArrayLike<number>, opts?: SparklineOptions): void;
        /** Proportional multi-segment breakdown bar with optional percentage legend. */
        segmentedBar(label: string, segments: readonly SegmentedBarItem[], opts?: SegmentedBarOptions): void;
        chart(label: string, series: readonly ChartSeries[], opts?: ChartOptions): void;
        gauge(label: string, value: number, min: number, max: number, opts?: GaugeOptions): number;
        progressRing(fraction: number, opts?: ProgressRingOptions): void;
        stat(label: string, value: string, opts?: StatOptions): void;
        alert(title: string, message: string, opts?: AlertOptions): boolean;
        emptyState(title: string, message: string, opts?: EmptyStateOptions): boolean;
        timeline(label: string, events: readonly TimelineItem[], opts?: TimelineOptions): void;
        keyValue(label: string, entries: readonly KeyValueItem[], opts?: KeyValueOptions): void;
        kbd(shortcut: string): void;
        codeView(label: string, text: string, opts?: CodeViewOptions): number;
        canvas(label: string, draw: (surface: DrawSurface) => void): void;
        canvas(label: string, opts: CanvasOptions, draw: (surface: DrawSurface) => void): void;
        property(label: string, fn: ContextCallback): void;
        group(title: string, fn: ContextCallback): void;
        card(title: string, fn: ContextCallback): void;
        card(title: string, opts: CardOptions, fn: ContextCallback): void;
        panel(label: string, fn: ContextCallback): void;
        panel(label: string, opts: PanelOptions, fn: ContextCallback): void;
        scroll(label: string, fn: ContextCallback): void;
        scroll(label: string, opts: PanelOptions, fn: ContextCallback): void;
        collapsing(label: string, defaultOpen?: boolean): boolean;
        accordion(label: string, sections: readonly string[], open: number, fn: (ui: Context, index: number) => void): number;
        tree(label: string, fn?: ContextCallback): boolean;
        tree(label: string, opts: TreeOptions, fn?: ContextCallback): boolean;
        window(title: string, fn: ContextCallback): boolean;
        window(title: string, opts: WindowOptions, fn: ContextCallback): boolean;
        /** Two-pane resizable split; collapses to natural vertical flow when configured. */
        split(label: string, ratio: number, first: ContextCallback, second: ContextCallback): number;
        split(label: string, ratio: number, opts: SplitOptions, first: ContextCallback, second: ContextCallback): number;
        openPopup(label: string): void;
        popup(label: string, fn: ContextCallback): boolean;
        contextMenu(label: string, fn: ContextCallback): boolean;
        openPopover(label: string): void;
        popover(label: string, fn: ContextCallback): boolean;
        popover(label: string, opts: PopoverOptions, fn: ContextCallback): boolean;
        openModal(label: string): void;
        modal(label: string, fn: ContextCallback): boolean;
        modal(label: string, opts: ModalOptions, fn: ContextCallback): boolean;
        openDialog(label: string): void;
        /** Platform-adaptive confirmation dialog (bottom action sheet on compact portrait phones, OS-ordered modal elsewhere). */
        dialog(label: string, opts: DialogOptions, fn?: ContextCallback): DialogResult;
        openCommandPalette(label: string): void;
        commandPalette(label: string, items: readonly CommandPaletteItem[], opts?: CommandPaletteOptions): number;
        openDrawer(label: string): void;
        drawer(label: string, fn: ContextCallback): boolean;
        drawer(label: string, opts: DrawerOptions, fn: ContextCallback): boolean;
        openSheet(label: string): void;
        sheet(label: string, fn: ContextCallback): boolean;
        closePopup(): void;
        tooltip(text: string, opts?: TooltipOptions): void;
        toast(message: string, opts?: ToastOptions): void;
        fab(label: string, opts?: FabOptions): boolean;
        menubar(fn: ContextCallback): void;
        appBar(title: string, fn: ContextCallback): void;
        navBar(label: string, items: readonly NavItem[], selected: number): number;
        navRail(label: string, items: readonly NavItem[], selected: number, opts?: NavRailOptions): number;
        scaffold(label: string, items: readonly NavItem[], selected: number, fn: ContextCallback): number;
        toolbar(fn: ContextCallback): void;
        statusbar(fn: ContextCallback): void;
        menu(label: string, fn: ContextCallback): boolean;
        menuItem(label: string, opts?: MenuItemOptions): boolean;
        dragSource(payload: DragPayload, opts?: DragSourceOptions): boolean;
        dropTarget(): DragPayload | null;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
