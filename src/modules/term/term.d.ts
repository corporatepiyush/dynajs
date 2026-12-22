/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:term
/** dyna:term — ANSI escape encoders, a bounded streaming VT500 parser, and a chunk-invariant terminal input decoder and encoder (keys) and a raw-mode terminal with guaranteed restore, async I/O, resize and a capability probe (tty), async prompts (prompt), the accessibility switch (a11y) and tables and progress output (format). Only `tty` and `prompt` are asynchronous; invalid arguments throw. */
declare module "dyna:term" {
    /** A color: palette index 0..255, "#rgb"/"#rrggbb", [r, g, b] (0..255) or null for the default. */
    type TermColor = number | string | [number, number, number] | null;

    /** Text attributes and colors; unknown keys throw. `underline` is true or a style name. */
    interface TermStyle {
        fg?: TermColor;
        bg?: TermColor;
        underlineColor?: TermColor;
        bold?: boolean;
        dim?: boolean;
        italic?: boolean;
        underline?: boolean | "none" | "single" | "double" | "curly" | "dotted" | "dashed";
        blink?: boolean;
        inverse?: boolean;
        hidden?: boolean;
        strikethrough?: boolean;
        overline?: boolean;
    }

    /** Terminal capabilities; default depth 24, underline styles/color and overline on, colon off. Unsupported features are downsampled or dropped. */
    interface TermProfile {
        /** Color depth in bits: 0 (none), 4 (16 colors), 8 (256) or 24 (truecolor). */
        depth?: 0 | 4 | 8 | 24;
        underlineStyles?: boolean;
        underlineColor?: boolean;
        overline?: boolean;
        /** Use ':' sub-parameters (38:2::r:g:b) for 38/48/58 instead of ';'. */
        colon?: boolean;
    }

    /** DEC private (default) or ANSI mode names for `ansi.mode`. */
    type TermMode = "wrap" | "cursor" | "mouse" | "mouseDrag" | "mouseAny" | "focus" | "mouseSgr" | "altScreen" | "paste" | "sync" | "graphemes" | "colorScheme" | "resize";

    namespace ansi {
        /** 0, 4, 8 or 24 for fd (default 1): FORCE_COLOR first (0/false: 0, 2: 8, 3: 24, else 4), then 0 for NO_COLOR, a non-terminal or TERM=dumb,
         * else 24 for COLORTERM truecolor/24bit, 8 for TERM *256color*, else 4. fd must be an integer 0..2^31-1 (TypeError/RangeError). */
        function colorDepth(fd?: number): 0 | 4 | 8 | 24;
        /** SGR sequence that resets, then sets the style (ESC[0m for none); throws TypeError/RangeError on bad arguments. */
        function sgr(style?: TermStyle | null, profile?: TermProfile): string;
        /** Text wrapped in sgr(style) and a reset; text is sanitized (newline and tab kept), so it cannot inject sequences. */
        function paint(text: string, style?: TermStyle | null, profile?: TermProfile): string;
        /** Nearest color at the depth (0 gives null, 4 an index 0..15, 8 an index 0..255, 24 "#rrggbb"); ties pick the lowest index. */
        function downsample(color: TermColor, depth: 0 | 4 | 8 | 24): number | string | null;
        /** CUP: 1-based row and column, each 1..65535. */
        function cursorTo(row: number, column: number): string;
        /** CUU/CUD/CUF/CUB by count 0..65535; count 0 returns "". */
        function cursorMove(direction: "up" | "down" | "forward" | "back", count: number): string;
        /** CHA: 1-based column 1..65535. */
        function cursorColumn(column: number): string;
        /** DECSC. */
        function cursorSave(): string;
        /** DECRC. */
        function cursorRestore(): string;
        /** DECTCEM show or hide. */
        function cursorVisible(visible: boolean): string;
        /** DECSCUSR; blink defaults to false, "default" ignores it. */
        function cursorShape(shape: "default" | "block" | "underline" | "bar", blink?: boolean): string;
        /** ED: erase below, above, all or all plus scrollback. */
        function eraseDisplay(mode: "below" | "above" | "all" | "scrollback"): string;
        /** EL: erase to the end, to the start or the whole line. */
        function eraseLine(mode: "end" | "start" | "all"): string;
        /** ECH: erase count characters, 1..65535. */
        function eraseChars(count: number): string;
        /** SU for lines > 0, SD for lines < 0, "" for 0; |lines| <= 65535. */
        function scroll(lines: number): string;
        /** DECSTBM region 1 <= top < bottom <= 65535; no arguments reset it; one argument throws. */
        function scrollRegion(top?: number, bottom?: number): string;
        /** Set or reset a mode by name or number 1..9999; `priv` defaults to true (DEC private). */
        function mode(mode: TermMode | number, on: boolean, priv?: boolean): string;
        /** DECSTR soft reset. */
        function softReset(): string;
        /** OSC 8 open; uri is 1..2083 bytes of 0x21..0x7e, id [A-Za-z0-9._-] up to 250; a scheme outside `schemes` (default http https mailto ftp ftps sftp ssh file tel) throws TypeError. */
        function hyperlink(uri: string, options?: { id?: string; schemes?: string[] }): string;
        /** OSC 8 close. */
        function hyperlinkEnd(): string;
        /** Sanitized text inside hyperlink(uri) and hyperlinkEnd(). */
        function link(text: string, uri: string, options?: { id?: string; schemes?: string[] }): string;
        /** OSC 9 notification, or OSC 777 with a title; control bytes throw, and an OSC 9 body that starts with digits and ';' is refused. */
        function notify(body: string, options?: { title?: string }): string;
        /** OSC 9;4 taskbar progress; percent 0..100 (default 0, ignored for remove/indeterminate). */
        function progress(state: "remove" | "normal" | "error" | "indeterminate" | "warning", percent?: number): string;
        /** OSC 133 shell-integration mark; exitCode 0..255 only for "done"; options are k=v text without control bytes. */
        function mark(kind: "prompt" | "input" | "output" | "done", options?: { exitCode?: number; options?: string }): string;
        /** OSC 7 working directory as a file URI with percent-encoded path; host defaults to empty. */
        function cwd(path: string, host?: string): string;
        /** OSC 52 clipboard write (never a query), base64 of up to 8 MiB; selection is 1..8 of c p q s 0-7 (default c). */
        function clipboard(data: ByteSource | string, selection?: string): string;
        /** Valid text with no C0, DEL, C1, ESC or Bidi_Control (U+061C 200E 200F 202A-202E 2066-2069); bad UTF-8 becomes U+FFFD.
         * visible shows C0/DEL as U+2400 pictures, C1 and bidi controls as U+FFFD; stripSequences drops whole sequences. */
        function sanitize(text: string, options?: { keepNewlines?: boolean; keepTabs?: boolean; visible?: boolean; stripSequences?: boolean }): string;
        /** sanitize with stripSequences, keepNewlines and keepTabs: an unterminated string sequence eats the rest of the input. */
        function strip(text: string): string;
        /** SGR 0. */
        const reset: "\x1b[0m";
    }

    /** One parse result; adjacent text (and dcs-data) runs are merged within a call, so only their boundaries depend on chunking. */
    type VtEvent =
        | { type: "text"; text: string }
        | { type: "exec"; code: number }
        | { type: "esc"; intermediates: string; final: string }
        | { type: "csi" | "dcs-start"; private: string; params: number[][]; intermediates: string; final: string }
        | { type: "osc"; code: number; data: string; term: "bel" | "st" | "c1" | "cancel" | "limit" }
        | { type: "apc" | "pm" | "sos"; data: string; term: "bel" | "st" | "c1" | "cancel" | "limit" }
        | { type: "dcs-data"; data: string }
        | { type: "dcs-end"; term: "bel" | "st" | "c1" | "cancel" | "limit" }
        | { type: "overflow"; in: "csi" | "esc" | "osc" | "dcs" | "apc" | "pm" | "sos" };

    /** Limits are bytes 16..268435456 (defaults 1 MiB osc/apc, 4 MiB dcs); c1 enables 8-bit C1 controls (0x80..0x9f). */
    interface VtParserOptions {
        maxOsc?: number;
        maxApc?: number;
        maxDcs?: number;
        c1?: boolean;
    }

    namespace vtparse {
        /** Largest data argument per call in bytes (256 KiB); longer input throws RangeError. */
        const maxFeedBytes: 262144;
        /** Parses a whole stream and ends it; params hold -1 for omitted values and one array per ';' group (':' sub-parameters inside), at most 32 parameters. */
        function parse(data: ByteSource | string, options?: VtParserOptions): VtEvent[];
        /** Streaming parser: chunks of any split give the same events; state is bounded by the limits. */
        class Parser implements Disposable {
            constructor(options?: VtParserOptions);
            /** Parses a chunk (at most maxFeedBytes) and returns its events; an incomplete UTF-8 or escape sequence waits for the next chunk. */
            feed(data: ByteSource | string): VtEvent[];
            /** Ends the stream: a dangling UTF-8 prefix becomes U+FFFD, an unfinished sequence is dropped. */
            end(): VtEvent[];
            /** Drops partial state without events. */
            reset(): void;
            close(): void;
            readonly closed: boolean;
            [Symbol.dispose](): void;
        }
    }

    /** `key` is the typed character ("a", "é"), or a name: "enter" "tab" "escape" "backspace" "up" "f1".."f35" "kp_enter" "left_shift" "media_play"...; a code point without a name is "U+XXXX". */
    type KeyName = string;

    /** One key press, repeat or release; `mods` is a `keys.Mod` bit mask, `text` the produced text, `shifted`/`base` the kitty alternate keys. */
    interface KeyEvent {
        type: "key";
        key: KeyName;
        action: "press" | "repeat" | "release";
        mods: number;
        text?: string;
        shifted?: string;
        base?: string;
    }

    /** SGR 1006 or X10 mouse report; x and y are 0-based cells, button 1..11 (1 left, 2 middle, 3 right, 4..7 wheel up/down/left/right, 8..11 extra), 0 for motion or an unknown release. */
    interface MouseEvent {
        type: "mouse";
        action: "press" | "release" | "move" | "drag" | "wheel";
        button: number;
        x: number;
        y: number;
        mods: number;
    }

    /** Bracketed paste: sanitized text (C0 but tab, newline and CR, DEL and C1 become spaces, bad UTF-8 U+FFFD), cut at `maxPaste` bytes with `dropped` counting the cut bytes. */
    interface PasteEvent {
        type: "paste";
        text: string;
        dropped: number;
        truncated: boolean;
        unterminated: boolean;
    }

    /** Focus in (true) or out (false), mode 1004. */
    interface FocusEvent {
        type: "focus";
        focused: boolean;
    }

    /** In-band resize report (mode 2048); pixel sizes are 0 when the terminal does not know them. */
    interface ResizeEvent {
        type: "resize";
        rows: number;
        cols: number;
        pixelWidth: number;
        pixelHeight: number;
    }

    /** A terminal reply to a query; `kind` selects the fields. `mode` state is 0 unknown, 1 set, 2 reset, 3 permanently set, 4 permanently reset; colors are 16-bit (0..65535). */
    type ReplyEvent = { type: "reply" } & (
        | { kind: "da1"; attributes: number[] }
        | { kind: "da2"; values: number[] }
        | { kind: "mode"; mode: number; state: number; private: boolean }
        | { kind: "kittyFlags"; flags: number }
        | { kind: "cursor"; row: number; column: number }
        | { kind: "cursorExt"; row: number; column: number; page: number }
        | { kind: "textSize"; rows: number; cols: number }
        | { kind: "pixelSize"; height: number; width: number }
        | { kind: "colorScheme"; scheme: "dark" | "light" }
        | { kind: "color"; target: "foreground" | "background" | "cursor" | "palette"; index?: number; r: number; g: number; b: number }
        | { kind: "tcap"; valid: boolean; name: string; value?: string; malformed: boolean }
        | { kind: "version"; text: string }
    );

    /** One OSC 5522 clipboard packet; `data` is the base64 text as sent (chunks are not decoded), `mime` and `password` are decoded, `invalid` flags bad base64. */
    interface ClipboardEvent {
        type: "clipboard";
        op: "read" | "write" | "wdata" | "walias" | "other";
        status: "ok" | "data" | "done" | "enosys" | "eperm" | "ebusy" | "eio" | "einval" | "efbig" | "other" | null;
        mime?: string;
        password?: string;
        data: string;
        invalid: boolean;
    }

    /** A sequence the decoder does not know (`introducer` "[" "O" "]" "P" "_"); `data` is the raw sequence (CSI/SS3, cut at 64 bytes) or the string body (OSC/DCS/APC); `malformed` marks a bad parameter list. */
    interface UnknownInputEvent {
        type: "unknown";
        introducer: string;
        data: string;
        truncated: boolean;
        malformed: boolean;
    }

    /** An OSC, DCS or APC string longer than `maxString` was dropped. */
    interface OverflowEvent {
        type: "overflow";
        in: "osc" | "dcs" | "apc";
    }

    /** Everything the input decoder produces. */
    type InputEvent = KeyEvent | MouseEvent | PasteEvent | FocusEvent | ResizeEvent | ReplyEvent | ClipboardEvent | UnknownInputEvent | OverflowEvent;

    /** Limits are bytes 16..268435456: `maxString` for OSC/DCS/APC (default 64 KiB), `maxPaste` for one paste (default 1 MiB); `rawPaste` keeps paste bytes unsanitized. */
    interface DecoderOptions {
        maxString?: number;
        maxPaste?: number;
        rawPaste?: boolean;
    }

    /** What a terminal in a given mode can express: `kitty` is the kitty keyboard flag mask 0..31, `modifyOtherKeys` 0..2, `appCursor` and `appKeypad` DECCKM/DECKPAM. */
    interface KeyEncodeOptions {
        kitty?: number;
        modifyOtherKeys?: 0 | 1 | 2;
        appCursor?: boolean;
        appKeypad?: boolean;
    }

    /** A key to encode; `key` is "" only for a text-only kitty event. Unknown properties throw. */
    interface KeyInput {
        key: KeyName;
        mods?: number;
        action?: "press" | "repeat" | "release";
        shifted?: string;
        base?: string;
        text?: string;
    }

    namespace keys {
        /** Modifier bits of `mods`: the kitty values (xterm sends 1 + bits in CSI parameters). */
        const Mod: { readonly shift: 1; readonly alt: 2; readonly ctrl: 4; readonly super: 8; readonly hyper: 16; readonly meta: 32; readonly capsLock: 64; readonly numLock: 128 };
        /** Largest data argument per call in bytes (256 KiB); longer input throws RangeError. */
        const maxFeedBytes: 262144;
        /** Decodes a whole stream and ends it; a lone ESC at the end is the Escape key. Bad arguments throw, bad input never does. */
        function parse(data: ByteSource | string, options?: DecoderOptions): InputEvent[];
        /** Bytes for a key in the given terminal mode ("" when that mode sends nothing, e.g. a plain release), or null when it cannot express the event; throws on a bad event. */
        function encodeKey(event: KeyInput, options?: KeyEncodeOptions): string | null;
        /** SGR 1006 report for a mouse event (x, y 0..65534, button 0..11); throws RangeError for an action/button pair that has no encoding (press needs 1..11, wheel 4..7). */
        function encodeMouse(event: { action: MouseEvent["action"]; button: number; x: number; y: number; mods?: number }): string;
        /** CSI I or CSI O. */
        function encodeFocus(focused: boolean): string;
        /** In-band resize report CSI 48;rows;cols;height;width t; sizes 0..65535, pixels 0..16777215. */
        function encodeResize(rows: number, cols: number, pixelWidth?: number, pixelHeight?: number): string;
        /** Bracketed paste around text; ESC and other C0 bytes except tab/newline/CR and DEL become spaces so the text cannot end the paste. */
        function encodePaste(text: string): string;
        /** Streaming decoder: any chunking gives the same events once `flush` follows the last chunk; state is bounded by the limits. */
        class Decoder implements Disposable {
            constructor(options?: DecoderOptions);
            /** Decodes a chunk (at most maxFeedBytes); a pending ESC, ESC O or ESC [ waits for the next byte or `flush`. */
            feed(data: ByteSource | string): InputEvent[];
            /** Input went idle (call after ~25 ms of silence): a pending ESC is the Escape key, ESC O and ESC [ are Alt+O and Alt+[. */
            flush(): InputEvent[];
            /** Ends the stream: flush, a dangling UTF-8 prefix is U+FFFD, an open paste is delivered with `unterminated`. */
            end(): InputEvent[];
            /** Drops partial state without events. */
            reset(): void;
            /** While true, CSI row;col R is a cursor report (reply "cursor"), else Ctrl+F3-style keys. Default false. */
            expectCursorReport(on: boolean): void;
            close(): void;
            readonly closed: boolean;
            [Symbol.dispose](): void;
        }
    }

    namespace tty {
        /** A terminal mode `enter` turns on and `leave` turns off: "alt" screen 1049, "paste" 2004, "focus" 1004, "resize" in-band 2048, "scheme" 2031, "hideCursor", "modifyOtherKeys" level 2,
         * "mouse" (1000), "mouseDrag" (1002) and "mouseMove" (1003) levels, all SGR 1006, and "kitty" keyboard flags pushed on the screen's stack. */
        type Mode = "alt" | "paste" | "focus" | "resize" | "scheme" | "hideCursor" | "modifyOtherKeys" | "mouse" | "mouseDrag" | "mouseMove" | "kitty";

        /** Options for `open`; a bad value throws TypeError or RangeError before the terminal is touched. */
        interface OpenOptions {
            /** Terminal device to open; default "/dev/tty" (the controlling terminal). */
            path?: string;
            /** Quiet time after a lone ESC before it is delivered as the Escape key, 0..1000 ms; default 25. 0 delivers it at once (a split ESC [ A then reads as Escape, [, A). */
            escapeMs?: number;
            /** Input decoder limits in bytes, 16..268435456: one paste (default 1 MiB) and one OSC/DCS/APC string (default 64 KiB). */
            maxPaste?: number;
            maxString?: number;
            /** Keep paste bytes unsanitized; default false. */
            rawPaste?: boolean;
            /** Keep signal keys (^C, ^Z, ^\) active in raw mode; default false (they arrive as key events). */
            isig?: boolean;
            /** Start the restore guardian (a detached process that restores the terminal if this process dies by SIGKILL) at the first `raw` or `enter`; default true. */
            guardian?: boolean;
            /** Bytes of unsent output one Tty queues, 1024..2^30; default 1 MiB. A `write` that would exceed it rejects with RangeError (code "ENOBUFS") and sends nothing. */
            maxWrite?: number;
        }

        /** What `probe` learned; every field is null or false until the terminal replies to its query (unknown = off). */
        interface Caps {
            /** True when the terminal answered the final device-attributes query, so every other field is final; false after the deadline. */
            complete: boolean;
            /** XTVERSION text (at most 96 bytes) or null. */
            version: string | null;
            /** Device attributes (DA1 parameters). */
            attributes: number[];
            /** Kitty keyboard flags in force, or null when the protocol is not supported. */
            kittyFlags: number | null;
            /** DECRQM answers: true when the terminal knows the mode (set, reset or locked). */
            modes: { sync: boolean; paste: boolean; focus: boolean; mouse: boolean; resize: boolean; scheme: boolean };
            /** "dark" or "light" from the color-scheme report, else null. */
            scheme: "dark" | "light" | null;
            /** Default foreground and background as [r, g, b] 0..255, or null. */
            foreground: [number, number, number] | null;
            background: [number, number, number] | null;
            /** Window size in pixels, or null. */
            pixelWidth: number | null;
            pixelHeight: number | null;
        }

        /** Opens a terminal in cooked mode and arms its restore (exit, signals, uncaught errors, `--timeout-ms`, SIGKILL via the guardian); throws Error (code "ENOTTY", "ENOENT", "EMFILE", ...) if it cannot.
         * Up to 16 terminals per process (EMFILE beyond); nothing is read or written until the first call on the Tty. */
        function open(options?: OpenOptions): Tty;

        /** A terminal: async iterator of decoded input, raw mode, mode helpers, a probe and queued output. Created by `open`, never by `new`.
         * I/O runs on the event loop and never blocks the JS thread; an unsettled call keeps the Tty alive. */
        class Tty implements AsyncIterableIterator<InputEvent>, Disposable {
            private constructor();
            /** Window size in cells and pixels (0 when unknown); follows SIGWINCH and in-band resize reports. */
            readonly rows: number;
            readonly cols: number;
            readonly pixelWidth: number;
            readonly pixelHeight: number;
            /** True after `close()`: `next` then resolves done and `read` 0; every other method but `close` throws TypeError. */
            readonly closed: boolean;
            /** True while raw mode is on. */
            readonly isRaw: boolean;
            /** True while the SIGKILL guardian is armed. */
            readonly guarded: boolean;
            /** Modes `enter` turned on and `leave` has not, in the order of `Mode`. */
            readonly modes: Mode[];
            /** Next decoded event, or `{ done: true }` at end of input or after `close`; one `next` or `read` at a time (TypeError otherwise).
             * A resize arrives as a ResizeEvent (SIGWINCH or mode 2048). At most 4096 events queue; unread input stays in the kernel. */
            next(): Promise<IteratorResult<InputEvent, undefined>>;
            /** Closes the Tty and resolves `{ done: true }`. */
            return(): Promise<IteratorResult<InputEvent, undefined>>;
            /** Reads up to buf.length raw input bytes (no decoding) into a Uint8Array; resolves 0 after `close` or at end of input.
             * One read, `next` or `probe` at a time. */
            read(buf: Uint8Array): Promise<number>;
            /** Queues the string (UTF-8) or bytes in call order, NULs included, and resolves when the terminal has taken all of them; rejects with Error (code from write(2)) on a failed write, RangeError "ENOBUFS" past `maxWrite`, or when closed first. */
            write(data: string | Uint8Array): Promise<void>;
            /** Turns raw mode on (default) or off; synchronous, no echo, no line editing, output processing kept. The first call arms the guardian. Throws Error if tcsetattr fails. */
            raw(on?: boolean): void;
            /** Turns the modes on in one write (ordered: alt screen, then the rest) and registers their undo once; a mode already on emits nothing. `kitty` is the flag set 1..31, default 3.
             * Resolves when the bytes are sent; at most 32 names (RangeError), unknown names throw TypeError. */
            enter(modes: Mode[], options?: { kitty?: number }): Promise<void>;
            /** Turns the modes off (all when omitted), last on first off; a mode that is off emits nothing. The kitty flags are popped only if `enter` pushed them. */
            leave(modes?: Mode[]): Promise<void>;
            /** Queries the terminal (needs raw mode, else TypeError) and resolves with what it answered within `timeoutMs` (1..5000, default 200) or when the final reply arrives, whichever is first. Never rejects for silence. */
            probe(options?: { timeoutMs?: number }): Promise<Caps>;
            /** Restores the modes and attributes, closes the descriptors, settles pending calls (`next` and `read` as done, `write` and `probe` rejected) and is idempotent. */
            close(): void;
            [Symbol.dispose](): void;
            [Symbol.asyncDispose](): Promise<void>;
            [Symbol.asyncIterator](): this;
        }
    }

    /** Rectangle in cells: x and y -1048576..1048576, width and height 0..1048576; the part outside a grid is clipped. */
    interface GridRect {
        x: number;
        y: number;
        width: number;
        height: number;
    }

    /** OSC 8 hyperlink: a URI string or { uri, id }; the URI rules and the default scheme list are those of `ansi.hyperlink`. */
    type GridLink = string | { uri: string; id?: string };

    /** One cell: `text` is its cluster (" " blank, "" the right half of a wide cell), `width` 0, 1 or 2. */
    interface GridCell {
        text: string;
        width: 0 | 1 | 2;
        style: TermStyle;
        link: { uri: string; id?: string } | null;
    }

    /** A `composite` layer: drawn bottom to top by `z` (default 0, ties keep array order); `src` defaults to the whole grid.
     *  A blank cell with the default background and no visible attribute is skipped unless `opaque`. */
    interface GridLayer {
        grid: grid.Grid;
        x: number;
        y: number;
        z?: number;
        src?: GridRect;
        opaque?: boolean;
    }

    /** Options of `Screen.render`; `repeat` and `erase` default to true, the other flags to false, profile to depth 24, cursor to "keep". */
    interface GridRenderOptions {
        /** Wrap non-empty frames in mode 2026 (synchronized output). */
        sync?: boolean;
        /** The terminal clusters graphemes (mode 2027); without it a cluster wider than the sum of its code points is shown as its first code point plus blanks. */
        graphemes?: boolean;
        /** Use REP (ESC[nb) for runs. */
        repeat?: boolean;
        /** Use EL and ECH for blank runs. */
        erase?: boolean;
        /** Keep the pen set after the frame instead of resetting it. */
        keepPen?: boolean;
        /** Use CR, LF and BS for cursor moves when shorter. */
        c0?: boolean;
        profile?: TermProfile;
        /** "keep" leaves the cursor, "hide" hides it, { x, y } shows it there (0-based). */
        cursor?: "keep" | "hide" | { x: number; y: number };
    }

    /** Cell grid, minimal frame diff and a terminal model. Pure synchronous CPU work; sides 0..65535, at most 4194304 cells (24 bytes each), else RangeError.
     *  A closed object throws TypeError; allocation failure throws and leaves the object unchanged. */
    namespace grid {
        const maxSide: 65535;
        const maxCells: 4194304;
        /** Cell buffer with clusters, widths (Unicode 18, as dyna:unicode), styles, links and a z-ordered compositor. */
        class Grid implements Disposable {
            /** `ambiguousWide` counts East Asian Ambiguous characters as 2 columns. */
            constructor(width: number, height: number, options?: { ambiguousWide?: boolean });
            readonly width: number;
            readonly height: number;
            /** Writes text from (x, y) inside `clip` (default the grid) and returns the column after it; controls and zero-width clusters are dropped,
             *  a wide cluster cut by an edge becomes blanks, a cluster keeps at most 31 bytes; at most 16 MiB, at most 65535 distinct links. */
            put(x: number, y: number, text: string, style?: TermStyle | Style | null, options?: { clip?: GridRect; link?: GridLink }): number;
            /** Repeats the first cluster of `text` (default " ") over the rectangle clipped to the grid; text without a printable cluster throws TypeError. */
            fill(rect: GridRect, text?: string, style?: TermStyle | Style | null, link?: GridLink): void;
            /** Blanks every cell with the style's background; links stay interned. */
            clear(style?: TermStyle | Style | null): void;
            /** Keeps the top-left overlap; a wide cell cut by the new edge becomes blank. */
            resize(width: number, height: number): void;
            /** RangeError outside the grid. */
            cell(x: number, y: number): GridCell;
            /** The row as text, blanks as spaces and no continuation cells; RangeError outside the grid. */
            rowText(y: number): string;
            /** Independent deep copy. */
            copy(): Grid;
            /** Equal cells (clusters, styles, links by URI and id); with `profile` both sides are first reduced to it. */
            equals(other: Grid, profile?: TermProfile): boolean;
            /** Draws up to 4096 layers (a layer may not be this grid) into this grid. */
            composite(layers: GridLayer[]): void;
            close(): void;
            readonly closed: boolean;
            [Symbol.dispose](): void;
        }
        /** Precompiled immutable style handle; accepted by Grid.put/fill with zero JS allocations per draw call. */
        class Style {
            constructor(spec?: TermStyle | null);
            with(spec: TermStyle | null): Style;
        }
        /** What the terminal is believed to show; `render` returns the minimal bytes that turn it into a grid and commits them. */
        class Screen implements Disposable {
            constructor(width: number, height: number, options?: { ambiguousWide?: boolean });
            readonly width: number;
            readonly height: number;
            /** The grid or surface must match screen size (RangeError); "" when unchanged; any error changes nothing. */
            render(grid: Grid | Surface, options?: GridRenderOptions): string;
            /** Renders diff directly into a Uint8Array with zero JS string allocation; returns bytes written or needed. */
            renderInto(grid: Grid | Surface, out: Uint8Array, options?: GridRenderOptions): number;
            /** Writes rendered diff bytes directly to tty without JS string allocation; null when nothing changed. */
            present(surface: Grid | Surface, tty: tty.Tty, options?: GridRenderOptions): Promise<void> | null;
            /** New size; the next render repaints everything. */
            resize(width: number, height: number): void;
            /** Forget what the terminal shows (foreign output, suspend); the next render clears and repaints. */
            invalidate(): void;
            /** Copy of the grid the terminal is believed to show. */
            front(): Grid;
            close(): void;
            readonly closed: boolean;
            [Symbol.dispose](): void;
        }
        /** Terminal emulator for replay checks: SGR, OSC 8, cursor moves, erase, scroll, insert and delete, deferred autowrap; unknown sequences are ignored. */
        class VtModel implements Disposable {
            /** `legacy` models a terminal without grapheme clustering (no mode 2027): every code point takes its own columns. */
            constructor(width: number, height: number, options?: { ambiguousWide?: boolean; legacy?: boolean });
            /** Applies a chunk of up to 262144 bytes (RangeError above); any split of a stream gives the same state.
             * Polls the interrupt about every 4 Mi cells of work; an interrupt leaves the chunk partly applied. */
            feed(data: ByteSource | string): void;
            /** Copy of the model's grid. */
            grid(): Grid;
            readonly cursor: { x: number; y: number; visible: boolean };
            close(): void;
            readonly closed: boolean;
            [Symbol.dispose](): void;
        }
    }

    /** A size: a number (fixed cells) or exactly one of fixed, percent (0..100 of the parent's inner size), ratio [a, b] (0 <= a <= b, b >= 1) or fill (weight 0..1024),
     *  with `min` (default 0) and `max` (default none); all values are integers 0..1073741823. */
    interface LayoutSize {
        fixed?: number;
        percent?: number;
        ratio?: [number, number];
        fill?: number;
        min?: number;
        max?: number;
    }

    /** One box: sizes default to fill 1, `direction` (default "row") lays out its children, `align` places them across it (alignSelf overrides per child).
     *  `border` is true or the sides, `padding` a number or [top, right, bottom, left]; the root's own size is ignored. */
    interface LayoutNode {
        width?: number | LayoutSize;
        height?: number | LayoutSize;
        direction?: "row" | "column";
        justify?: "start" | "end" | "center" | "between" | "around" | "evenly";
        align?: "start" | "end" | "center";
        alignSelf?: "start" | "end" | "center";
        border?: boolean | ("top" | "right" | "bottom" | "left")[];
        padding?: number | [number, number, number, number];
        gap?: number;
        children?: LayoutNode[];
    }

    /** A placed node: border box, inner box (after border and padding) and its children in order. */
    interface LayoutResult {
        x: number;
        y: number;
        width: number;
        height: number;
        inner: { x: number; y: number; width: number; height: number };
        children: LayoutResult[];
    }

    /** Integer-exact row/column constraint solver; pure, synchronous and deterministic, at most 1048576 nodes (RangeError beyond). */
    namespace layout {
        const maxNodes: 1048576;
        const maxSize: 1073741823;
        const maxWeight: 1024;
        /** Children keep their order, stay inside the parent's inner box and never overlap; rounding is largest remainder (lower index first).
         *  A deficit shrinks children in proportion to size - min, the rest is cut from the end; `area` x and y default to 0; invalid input throws. */
        function solve(root: LayoutNode, area: { x?: number; y?: number; width: number; height: number }): LayoutResult;
    }

    namespace lineedit {
        /** Bits returned by key, insert, paste and set (OR-combined). */
        const Event: { readonly changed: 1; readonly accept: 2; readonly cancel: 4; readonly eof: 8; readonly bell: 16; readonly clear: 32; readonly unbound: 64 };
        /** Largest maxBytes: 64 MiB. */
        const maxBytes: 67108864;

        /** replace is UTF-16 units before the cursor to overwrite (default: the trailing non-blank run). */
        interface Completion {
            replace?: number;
            items: string[];
        }

        interface HistoryOptions {
            /** Entries kept, 1..2097152 (default 1000); the oldest is evicted. */
            max?: number;
            /** UTF-8 bytes kept, 1..2^30 (default 16 MiB); a longer line is not kept. */
            maxBytes?: number;
            /** Default "none"; "all" moves an older equal entry to the end. */
            dedupe?: "none" | "consecutive" | "all";
            /** Skip lines that start with a space (default false). */
            ignoreSpace?: boolean;
        }

        /** Unknown keys, wrong types and out-of-range values throw; limits count UTF-8 bytes after sanitising. */
        interface EditorOptions {
            /** "emacs" (default) or "vi" (starts in insert mode; esc enters normal mode). */
            mode?: "emacs" | "vi";
            /** Newlines allowed (default false: they become spaces); enter accepts, C-j and M-enter insert one. */
            multiline?: boolean;
            /** With multiline, enter inserts a newline and C-j accepts. */
            enterNewline?: boolean;
            /** Render breaks rows after spaces (default: at the column). */
            wordWrap?: boolean;
            /** Line limit 1..67108864 bytes (default 1 MiB); excess is cut at a grapheme and reports bell. */
            maxBytes?: number;
            /** Per-paste limit, 1..67108864 bytes (default maxBytes). */
            maxPaste?: number;
            /** Undo budget 64..2^30 bytes (default 1 MiB); a step above it is still kept, so memory can reach the budget plus that step.
             * Such a step and everything older is evicted by the next recorded edit (undo it first to keep the older steps). */
            undoBytes?: number;
            /** Kill ring entries 1..1024 (default 60). */
            killRing?: number;
            /** Kill ring bytes 1..2^30 (default 1 MiB). */
            killBytes?: number;
            /** Tab stops 1..64 (default 8), counted from the screen column. */
            tabWidth?: number;
            /** East Asian Ambiguous characters take 2 columns (default false). */
            ambiguousWide?: boolean;
            /** Password mode: up to 16 bytes echoed per grapheme ("" shows nothing); no undo, kill ring, history, search or completion;
             *  the buffer is wiped on clear and close. */
            mask?: string;
            history?: HistoryOptions;
            /** Called on tab with the text before and after the cursor; a throw propagates and leaves the line unchanged.
             *  At most 4096 candidates of 1 MiB are kept; other Editor methods called from it throw TypeError. */
            complete?: (before: string, after: string) => string[] | Completion | null | undefined;
            /** Tab cycles the candidates instead of inserting their common prefix. */
            menu?: boolean;
        }

        type Command =
            | "accept-line" | "newline-or-accept" | "cancel" | "delete-char-or-eof" | "beginning-of-line" | "end-of-line" | "forward-char" | "backward-char"
            | "forward-word" | "backward-word" | "up-line-or-history" | "down-line-or-history" | "beginning-of-history" | "end-of-history"
            | "history-search-backward" | "history-search-forward" | "reverse-search-history" | "forward-search-history" | "delete-char" | "backward-delete-char"
            | "kill-line" | "unix-line-discard" | "unix-word-rubout" | "kill-word" | "backward-kill-word" | "yank" | "yank-pop" | "transpose-chars" | "transpose-words"
            | "upcase-word" | "downcase-word" | "capitalize-word" | "undo" | "redo" | "insert-newline" | "complete" | "menu-complete" | "menu-complete-backward" | "clear-screen" | "abort";

        interface RenderOptions {
            /** Columns used on the first row, 0..cols (default 0); a full prompt still leaves one column. */
            promptWidth?: number;
            /** Return at most this many rows, 1..16777216, ending at the cursor row (default all). */
            rows?: number;
        }

        interface Rendered {
            /** Display text per row (tabs expanded, password masked); no newlines. */
            lines: string[];
            /** Index of lines[0] among all rows. */
            top: number;
            rowCount: number;
            /** 0-based within lines; a cursor after a full row sits at column 0 of an extra row. */
            cursorRow: number;
            cursorCol: number;
            /** Candidates shown by a second tab or by menu mode. */
            completions: string[];
            /** Selected candidate, -1 outside menu mode. */
            completionIndex: number;
            /** Incremental history search while active, else null. */
            search: { query: string; backward: boolean; failing: boolean } | null;
            viNormal: boolean;
        }

        /** Pure synchronous line editor: grapheme cursor, kill ring, undo, history, search, completion, emacs and vi keys. */
        class Editor implements Disposable {
            constructor(options?: EditorOptions);
            /** Name: [C-][M-][S-] then enter tab backspace delete esc space left right up down home end pageup pagedown insert f1..f12 or one grapheme (a modifier only before a single code point);
             *  esc then key is M-key. Returns Event bits; a bad name throws RangeError. */
            key(name: string): number;
            /** Types at the cursor or into a search: bad UTF-8 becomes U+FFFD, controls but tab a space, CR and CRLF a LF (a space unless multiline).
             *  Returns Event bits. */
            insert(text: string): number;
            /** Like insert as one undo step, cut at maxPaste. */
            paste(text: string): number;
            /** Replaces the line and resets undo; cursor is a UTF-16 index rounded up to a grapheme boundary (default end). */
            set(text: string, cursor?: number): number;
            /** Empties the line (buffer wiped); history and kill ring stay. */
            clear(): void;
            /** Returns the line, adds it to history (not in password mode) and clears the editor. */
            take(): string;
            /** Binds a key name to a command in the emacs and vi insert maps (null unbinds); unknown names throw RangeError. */
            bind(key: string, command: Command | null): void;
            /** Lays out the line in cols columns (1..16777216) and remembers cols for up and down. */
            render(cols: number, options?: RenderOptions): Rendered;
            /** Dispatches an InputEvent directly in C and returns the lineedit.Event bitmask. */
            handle(ev: InputEvent): number;
            /** Adds a history line under the dedupe rules; false when skipped (empty, ignored, duplicate, password mode). Edits to
             * recalled entries last until set, add, accept or clear; newest max(maxBytes, history.maxBytes) bytes are kept. */
            addHistory(line: string): boolean;
            history(): string[];
            clearHistory(): void;
            killRing(): string[];
            readonly value: string;
            /** UTF-16 index into value. */
            readonly cursor: number;
            close(): void;
            readonly closed: boolean;
            [Symbol.dispose](): void;
        }
    }

    /** Raw pixels: `data` is exactly width * height * channels bytes, rows tight; `format` rgba (default, straight alpha) or rgb. Sides 1..65535, at most 33554432 pixels (RangeError). */
    interface ImagePixels {
        width: number;
        height: number;
        data: ByteSource;
        format?: "rgba" | "rgb";
    }

    /** Placement keys of a kitty image; 0 or absent means unset. `source` crops in pixels, `cellOffset` shifts inside the first cell, `parent` makes it relative (x, y in cells, +-1048576). */
    interface KittyPlacement {
        placement?: number;
        columns?: number;
        rows?: number;
        z?: number;
        noMove?: boolean;
        virtual?: boolean;
        source?: { x?: number; y?: number; width?: number; height?: number };
        cellOffset?: { x?: number; y?: number };
        parent?: { id: number; placement?: number; x?: number; y?: number };
    }

    /** A terminal reply to a graphics command: ids are 0 when absent, `code` "" when none, `keys` the control keys other than i, I and p. */
    interface KittyReply {
        id: number;
        number: number;
        placement: number;
        ok: boolean;
        code: string;
        message: string;
        keys: Record<string, string>;
    }

    /** `id` and `number` are mutually exclusive (0..4294967295); `quiet` 1 hides OK replies, 2 hides errors. `medium` "direct" (default) sends `data` as bytes, the others take a string: absolute path, temp path containing tty-graphics-protocol, shm name. */
    interface KittyTransmitOptions {
        /** "indexed" (1 byte per pixel, a terminal palette index) and "indexed-alpha" (index, alpha) need kitty 0.50; TypeError in frames. */
        format?: "rgb" | "rgba" | "png" | "indexed" | "indexed-alpha";
        /** zlib-compresses the payload (o=z; "direct" medium only, else TypeError); on the pool under `async.offload`. */
        compress?: boolean;
        width?: number;
        height?: number;
        medium?: "direct" | "file" | "temp" | "shm";
        size?: number;
        offset?: number;
        id?: number;
        number?: number;
        quiet?: 0 | 1 | 2;
        display?: KittyPlacement;
    }

    /** Escape-sequence encoders for terminal images: kitty graphics, sixel, iTerm2 OSC 1337 and half-block/quadrant/braille cells. Pure; the caller probes the terminal (`tty`) and picks one.
     *  Invalid arguments throw TypeError/RangeError, over-cap sizes RangeError; sync calls run on the JS thread, `async.offload(fn, ...)` runs the pure stretch on the pool (input copied, the hop holds the JS thread ~2 us, so it pays off above ~8 KB or ~128 pixels). */
    namespace image {
        const maxSide: 65535;
        const maxPixels: 33554432;
        const maxBytes: 134217728;
        const maxColors: 256;
        const maxPlaceholders: 297;
        const chunkSize: 4096;
        /** Sixel DCS sequence (palette percent lattice, RLE, raster size, P2 1 when pixels are transparent); `colors` 2..256 (default 256), `method` median cut (exact when the image has few colors) or fixed grid,
         *  `dither` none (default), ordered or floyd, alpha below `alphaCutoff` (1..255, default 128) is transparent, `background` [r,g,b] composites instead. Output over 512 MiB is a RangeError. */
        function sixel(image: ImagePixels, options?: { colors?: number; method?: "median" | "fixed"; dither?: "none" | "ordered" | "floyd"; alphaCutoff?: number; background?: [number, number, number] }): string;
        /** Rows joined by "\n" of half-block (1x2 pixels per cell), quadrant (2x2) or braille (2x4) cells with SGR at `profile` (default truecolor); `columns`/`rows` shrink the image to fit inside that many cells keeping its aspect, never enlarging (box average,
         *  alpha-weighted), none keeps the pixel size (at most 4194304 cells, else RangeError). Transparent pixels keep the default colors; `alphaCutoff` and `background` as for sixel. */
        function cells(image: ImagePixels, options?: { mode?: "half" | "quadrant" | "braille"; columns?: number; rows?: number; alphaCutoff?: number; background?: [number, number, number]; profile?: TermProfile }): string;
        /** OSC 1337 File= inline image for PNG bytes (checked by `info`); width and height are cells, "auto", "<n>px" or "<n>%" (1..100), `name` at most 255 bytes without controls; never downloads (inline=1 only). */
        function iterm2(png: ByteSource, options?: { name?: string; width?: number | string; height?: number | string; stretch?: boolean; noMove?: boolean; terminator?: "bel" | "st" }): string;
        /** Size of a PNG from its signature and IHDR (no decoding); TypeError if not a PNG header, RangeError above 65535 per side or 33554432 pixels. */
        function info(png: ByteSource): { width: number; height: number };
        /** Kitty graphics protocol (APC G) encoders; every result is complete sequences, payloads base64 in chunks of 4096 bytes (follow-up chunks carry only m). */
        namespace kitty {
            /** a=t, or a=T with `display`; direct data must be exactly width * height * bytes per pixel or a PNG (checked, no width/height); more than 134217728 bytes is a RangeError. */
            function transmit(data: ByteSource | string, options?: KittyTransmitOptions): string;
            /** a=f animation frame: `x`,`y` offset, `base` frame to copy, `edit` frame (0 = new), `gap` ms (negative = gapless), `overwrite` instead of alpha blend, `background` 32-bit RGBA; needs `id` or `number`. */
            function frame(data: ByteSource | string, options: KittyTransmitOptions & { x?: number; y?: number; base?: number; edit?: number; gap?: number; overwrite?: boolean; background?: number }): string;
            /** a=p for exactly one of `id` and `number`, with the placement keys of `KittyPlacement`. */
            function place(options: KittyPlacement & { id?: number; number?: number; quiet?: 0 | 1 | 2 }): string;
            /** a=d: `what` is one of aAiInNcCfFpPqQrRxXyYzZ (upper case also frees the data); only the fields its letter uses may be set (id, number, placement, x, y, z), cells are 1-based. */
            function remove(options: { what: string; id?: number; number?: number; placement?: number; x?: number; y?: number; z?: number; quiet?: 0 | 1 | 2 }): string;
            /** a=a: `state` stop, wait or loop, `edit`/`current` frames, `gap` ms, `loops` (1 infinite, n = n-1 repeats); at least one of them and exactly one of `id` and `number`. */
            function animate(options: { id?: number; number?: number; state?: "stop" | "wait" | "loop"; edit?: number; current?: number; loops?: number; gap?: number; quiet?: 0 | 1 | 2 }): string;
            /** a=c: copy a rectangle (`width` x `height`, 0 = all) of frame `from` at (sourceX, sourceY) onto frame `to` at (x, y). */
            function compose(options: { id?: number; number?: number; from: number; to: number; x?: number; y?: number; width?: number; height?: number; sourceX?: number; sourceY?: number; overwrite?: boolean; quiet?: 0 | 1 | 2 }): string;
            /** a=q probe of a 1x1 pixel (`format`, default rgb), or with `feature` (kitty 0.50) a keys query using `display`; send it before DA1: a reply first means supported. */
            function query(options: { id: number; feature?: "a" | "c" | "d" | "f" | "p" | "q" | "t" | "T"; display?: KittyPlacement; format?: "rgb" | "rgba" | "indexed" | "indexed-alpha" }): string;
            /** One reply, the whole APC sequence or its body (`data` of an unknown "_" input event); null when it is not one or is over 4096 bytes. */
            function parseReply(data: ByteSource | string): KittyReply | null;
            /** U+10EEEE placeholder rows (columns x rows, 1..297) for a virtual placement; the image id is the foreground color (24-bit, or the 256 palette when `indexed`, id <= 255), `placement` the underline color. */
            function placeholders(options: { id: number; placement?: number; columns: number; rows: number; indexed?: boolean }): string;
        }
    }
    namespace prompt {
        /** Cancel (Ctrl-C, Esc, abort) rejects AbortError code "ECANCELED"; Ctrl-D on empty input or end of input rejects Error code "EOF" (line mode uses the default if given). */
        interface PromptOptions {
            /** Shown above the input; control sequences are stripped; at most 4096 UTF-16 units. */
            message: string;
            /** Aborting rejects with signal.reason (AbortError by default); an already aborted signal rejects at once. */
            signal?: AbortSignal;
            /** 1..2147483647 ms; expiry rejects TimeoutError code "ETIMEDOUT". */
            timeoutMs?: number;
            /** Terminal to use (not closed afterwards); ignored in accessibility mode and when stdin is not a terminal. */
            tty?: tty.Tty;
            /** Overrides a11y.enabled() for this prompt: plain numbered lines read from stdin. */
            a11y?: boolean;
            /** Where the line fallback writes (default "stderr"); an interactive prompt draws on the terminal. */
            output?: "stdout" | "stderr";
            /** Runs on each submitted value; false or a string (shown as the error) re-asks, a throw rejects; line mode gives up after 100 refusals (EINVAL). */
            validate?: (value: any) => boolean | string | void | Promise<boolean | string | void>;
        }

        interface TextOptions extends PromptOptions {
            /** At most 1 MiB and maxBytes (else RangeError); accepted on empty input. */
            default?: string;
            /** Dim hint shown while the input is empty; at most 256 UTF-16 units. */
            placeholder?: string;
            /** Answer limit in UTF-8 bytes, 1..1048576 (default 1048576); the line fallback asks again past it. */
            maxBytes?: number;
        }

        interface PasswordOptions extends PromptOptions {
            /** Echo string per character, at most 16 UTF-8 bytes (default "*", "" shows nothing). */
            mask?: string;
            /** Resolve a Uint8Array of UTF-8 bytes instead of a string. */
            asBytes?: boolean;
            /** Answer limit in UTF-8 bytes, 1..1048576 (default 1048576); the line fallback asks again past it. */
            maxBytes?: number;
        }

        interface ConfirmOptions extends PromptOptions {
            /** Answer for an empty line (default none: asks again). */
            default?: boolean;
        }

        /** `value` (default: label) is what the prompt resolves; labels and hints are limited to 65536 UTF-8 bytes each. */
        interface Choice<T = string> {
            label: string;
            value?: T;
            hint?: string;
            disabled?: boolean;
        }

        interface ListOptions<T> extends PromptOptions {
            /** 1..4194304 choices (an empty list throws RangeError); strings stand for { label }. */
            choices: (string | Choice<T>)[];
            /** Visible rows 1..100 (default 10, at most the terminal height minus 4); the line fallback lists at most 1000 choices. */
            rows?: number;
        }

        interface SelectOptions<T> extends ListOptions<T> {
            /** Value under the cursor first; throws RangeError when not a choice or disabled. */
            default?: T;
        }

        interface MultiselectOptions<T> extends ListOptions<T> {
            /** Values selected first. */
            default?: T[];
            /** Fewest selections accepted, 0..choices.length (default 0). */
            min?: number;
            /** Most selections, 1..choices.length (default unlimited). */
            max?: number;
        }

        interface NumberOptions extends PromptOptions {
            default?: number;
            min?: number;
            max?: number;
            /** Refuse fractions, exponents and values beyond 2^53. */
            integer?: boolean;
        }

        /** One line (editor, or stdin line off a terminal or in a11y mode). One prompt per thread, one per process without its own tty,
         * else Error code "EBUSY"; unread stdin passes to the next prompt in any Worker. Invalid options throw synchronously. */
        function text(options: TextOptions): Promise<string>;
        /** Reads a line without echo; with no terminal and no way to hide input it rejects Error code "ENOTTY". */
        function password(options: PasswordOptions & { asBytes: true }): Promise<Uint8Array>;
        function password(options: PasswordOptions): Promise<string>;
        /** Accepts y, yes, n, no (any case); an empty line takes the default. */
        function confirm(options: ConfirmOptions): Promise<boolean>;
        /** Arrow keys, Home/End, PageUp/PageDown move; Enter accepts; disabled choices are skipped. The line fallback numbers the choices. */
        function select<T = string>(options: SelectOptions<T>): Promise<T>;
        /** Space toggles, a selects all, n none; the line fallback takes numbers like "1,3 5-7". */
        function multiselect<T = string>(options: MultiselectOptions<T>): Promise<T[]>;
        /** Like select with a typed fuzzy filter (smart case, cut at 256 code points) that ranks by score, then length, then order. */
        function search<T = string>(options: SelectOptions<T>): Promise<T>;
        /** Strict decimal text: optional sign, fraction and exponent, finite, at most 64 characters. */
        function number(options: NumberOptions): Promise<number>;

        interface FuzzyMatch {
            index: number;
            score: number;
            /** UTF-16 indexes of the matched characters in the item (with `positions`). */
            positions: number[];
        }

        /** Best matches for query (at most 256 code points; items scored on their first 1024) by score, then fewer characters, then index; limit 0..2^31-1 (default 100), positions default true. */
        function fuzzy(query: string, items: string[], options?: { limit?: number; positions?: boolean }): FuzzyMatch[];

        interface ListViewOptions {
            /** Bold the matched characters (default false). */
            highlight?: boolean;
            /** Color the cursor line and markers (default false). */
            color?: boolean;
        }

        interface ListView {
            lines: string[];
            /** Index in the view of the first line shown. */
            first: number;
            /** Line of the cursor within lines, -1 when none. */
            cursor: number;
            /** Items in the view. */
            total: number;
            selected: number;
        }

        type ListCommand = "up" | "down" | "pageUp" | "pageDown" | "home" | "end" | "toggle" | "all" | "none";

        interface ListConfig {
            hints?: string[];
            /** Indexes that cannot be chosen. */
            disabled?: number[];
            multiple?: boolean;
            /** Moves wrap at the ends (default false). */
            wrap?: boolean;
            minSelected?: number;
            maxSelected?: number;
            /** Count East Asian ambiguous characters as two columns. */
            ambiguousWide?: boolean;
        }

        /** Filterable list state (the engine of select, multiselect and search); up to 4194304 labels of 65536 bytes, 256 MiB in all, else RangeError. Native and synchronous: setQuery filters incrementally, 1024 items per interrupt poll. */
        class List {
            constructor(labels: string[], options?: ListConfig);
            /** Filters by a fuzzy query (at most 256 code points, else RangeError) and returns the match count; the cursor moves to the first enabled match. */
            setQuery(query: string): number;
            /** Returns 1 when the view changed, 2 when nothing could move (a bell). */
            command(name: ListCommand): number;
            /** Marks an enabled item in a multiple list; throws RangeError past maxSelected. */
            select(index: number, on: boolean): void;
            goto(index: number): void;
            /** null when the list can be accepted, else "empty" or "min". */
            accept(): null | "empty" | "min";
            /** Original indexes: the cursor item, or the selected ones ascending in a multiple list. */
            result(): number[];
            render(cols: number, rows: number, options?: ListViewOptions): ListView;
            /** Items in the list. */
            readonly size: number;
            /** Items in the current view. */
            readonly matches: number;
            /** Original index under the cursor, or -1. */
            readonly current: number;
            readonly selected: number;
        }
    }

    /** Terminal formatting, pure and sync (no I/O): widths are display columns, controls are removed from text.
     * Each string is at most 16 MiB, all of one call's strings 256 MiB (RangeError). */
    namespace format {
        /** Text, a number, or text with a style. Controls and escape sequences are removed; newlines break lines, tabs expand to 8 columns. */
        type Cell = string | number | { text: string | number; style?: TermStyle | null };

        /** Rows on demand: `row` is called once per rendered row index, only for [offset, offset + limit). */
        interface VirtualRows {
            count: number;
            row: (index: number) => Cell[];
        }

        interface Column {
            align?: "left" | "right" | "center";
            /** Fixed display columns 1..65535, never shrunk. */
            width?: number;
            minWidth?: number;
            maxWidth?: number;
            style?: TermStyle | null;
        }

        /** Unknown keys throw. Short rows pad with empty cells; without VirtualRows, more align/columns entries than columns is a RangeError. */
        interface TableOptions {
            head?: (string | { text: string; style?: TermStyle | null })[];
            columns?: (Column | null | undefined)[];
            align?: ("left" | "right" | "center")[];
            /** Default "simple": two-space columns and a dashed rule under the head. */
            border?: "simple" | "none" | "ascii" | "unicode" | "rounded" | "heavy" | "double";
            rowSeparators?: boolean;
            /** Total width budget 1..65535: the widest columns shrink first, never below max(1, minWidth, widest grapheme). */
            width?: number;
            /** How a cell wider than its column fits; default "wrap" (word wrap, long words split). "truncate" ends with an ellipsis. */
            overflow?: "wrap" | "truncate";
            /** First row index rendered; default 0. */
            offset?: number;
            /** Rows rendered; required (0..65536) with VirtualRows. */
            limit?: number;
            headStyle?: TermStyle | null;
            /** Default: truecolor, or no styles when NO_COLOR is set or TERM is "dumb". */
            profile?: TermProfile;
            /** Default a11y.enabled(): one "N. head: value; ..." line per row, no borders or styles. */
            a11y?: boolean;
        }

        /** Rows in display columns (UAX #29/#11); a table past 16 Mi cells, 256 MiB of text or output is a RangeError. Pure and sync; under async.offload large input renders on the pool. */
        function table(rows: Cell[][] | VirtualRows, options?: TableOptions | null): string;

        /** A tree node: its label, or label with children and a style. Newlines in a label continue under it. */
        type TreeNode = string | { label: string; children?: TreeNode[] | null; style?: TermStyle | null };

        interface TreeOptions {
            /** Connectors; default "unicode". */
            guides?: "unicode" | "rounded" | "ascii";
            /** Total width 1..65535: long labels wrap (default) or truncate. */
            width?: number;
            overflow?: "wrap" | "truncate";
            /** Default 64, at most 256; a deeper tree (or a cycle) is a RangeError, as are more than 2^20 nodes. */
            maxDepth?: number;
            profile?: TermProfile;
            /** Default a11y.enabled(): numbered items indented two columns per level. */
            a11y?: boolean;
        }

        /** A node or a forest as an indented tree. Pure and sync; under async.offload large trees render on the pool. */
        function tree(root: TreeNode | TreeNode[], options?: TreeOptions | null): string;

        interface WrapOptions {
            /** "justify" pads word gaps on every line but a paragraph's last. */
            align?: "left" | "right" | "center" | "justify";
            /** "greedy" (default) or "optimal": least squared slack, single spaces; a RangeError
             * past 2^22 words or 2^28 candidate line fits in one paragraph. */
            algorithm?: "greedy" | "optimal";
            /** Split words longer than a line; default true. */
            hard?: boolean;
            /** Spaces before each paragraph's first line, and before the others (default: the same). */
            indent?: number;
            hangingIndent?: number;
        }

        /** Lines of at most `width` (1..65535) display columns, wider only for one wide grapheme, an unsplit word or an indent (0..65535) leaving no room. Controls are removed. */
        function wrap(text: string, width: number, options?: WrapOptions | null): string[];

        interface BoxOptions {
            title?: string;
            /** Total columns including the frame; default fits the content. RangeError when no column is left inside. */
            width?: number;
            /** Spaces inside each side border, 0..256, default 1. */
            padding?: number;
            border?: "ascii" | "unicode" | "rounded" | "heavy" | "double";
            align?: "left" | "right" | "center";
            /** Default a11y.enabled(): "title:" and the wrapped lines, no frame. */
            a11y?: boolean;
        }

        /** Wrapped text in a frame (default "rounded") with an optional title in the top edge. */
        function box(text: string, options?: BoxOptions | null): string;

        interface MarkdownTermOptions {
            /** Display columns 1..65535, default 80; code block lines are never wrapped. */
            width?: number;
            /** Default: truecolor, or no styles when NO_COLOR is set or TERM is "dumb". */
            profile?: TermProfile;
            /** OSC 8 hyperlinks when styled (default true); otherwise "text (url)". */
            links?: boolean;
            /** "|", "-" and ascii table borders instead of box drawing. */
            ascii?: boolean;
            /** Default a11y.enabled(): no escapes or box drawing, "Heading N:" headings, one line per table row. */
            a11y?: boolean;
        }

        /** Markdown of dyna:html's MarkdownToHTML dialect (CommonMark, GFM tables and strikethrough; raw HTML stays text) as terminal lines; controls are removed.
         * URLs outside ansi.hyperlink's schemes are dropped. Over 16 MiB of input or 256 MiB of output is a RangeError; large input renders on the pool under async.offload. */
        function markdown(text: string, options?: MarkdownTermOptions | null): string;

        /** Methods return the text to write ("" if unchanged), or call `write` with it and return its result (undefined if unchanged).
         * If `write` throws, the text counts as unshown: repeat the call and it is written again. A rejected promise is not retried. */
        interface LiveOptions<R> {
            write?: (text: string) => R;
            /** Milliseconds; default a monotonic clock. No timers are used: output happens only inside calls. */
            clock?: () => number;
            /** Default a11y.enabled(): plain lines, at most one per `interval` ms (default 5000) besides the first and last. */
            a11y?: boolean;
            interval?: number;
        }

        /** One-line progress bar with an ETA; total in (0, 1e15], width 1..1000 cells (default 20), interval 0..86400000 ms.
         * `native` sends OSC 9;4 (terminal-drawn) instead, ignored in a11y mode. */
        class ProgressBar<R = string> {
            constructor(options: LiveOptions<R> & { total: number; label?: string; width?: number; unicode?: boolean; native?: boolean });
            /** Value 0..total (RangeError outside, or after finishing); reaching total ends the line. */
            update(value: number): R;
            /** Ends the line or clears the native bar; idempotent. */
            done(): R;
        }

        /** Single-line spinner over "|/-\\"; `tick` advances one frame. Calls out of order are RangeErrors. */
        class Spinner<R = string> {
            constructor(options?: (LiveOptions<R> & { text?: string; native?: boolean }) | null);
            start(): R;
            tick(): R;
            /** Clears the line, or leaves `text` as the final line. */
            stop(text?: string): R;
        }

        /** A status line rewritten in place only when its text changes; `width` truncates it (0: off). */
        class StatusLine<R = string> {
            constructor(options?: (LiveOptions<R> & { width?: number }) | null);
            set(text: string): R;
            /** Writes the final text (default the last set) and ends the line; idempotent. */
            done(text?: string): R;
        }
    }

    namespace a11y {
        /** Whether prompts use plain lines: set() override, else DYNA_A11Y (0, false, off, no turn it off), else TERM=dumb. */
        function enabled(): boolean;
        /** Overrides the environment for the process; null removes the override. */
        function set(value: boolean | null): void;
        /** False when NO_COLOR is set and non-empty or TERM is "dumb". */
        function color(): boolean;
        /** The resolved switch and where it came from; animation and box drawing are off, numbered choices and status lines on, when enabled. */
        function settings(): { enabled: boolean; source: "none" | "option" | "env" | "term"; animation: boolean; boxDrawing: boolean; color: boolean; numberedChoices: boolean; statusLines: boolean };
    }

    /** Precompiled immutable style handle; draw calls on Surface/views accept Style or null. */
    class Style {
        constructor(spec?: TermStyle | null);
        /** Returns a new Style with spec overlaid on this style. */
        with(spec: TermStyle | null): Style;
    }

    /** Style handle or null for default styling. */
    type Paint = Style | null;

    /** Rectangle in cells: x, y, width and height integers. */
    type Rect = GridRect;

    /** Cell value accepted by Surface.text and Surface.table. */
    type Cell = string | number;

    /** Layout node with optional id for compiled Layout lookup. */
    interface CompiledLayoutNode extends Omit<LayoutNode, "children"> {
        id?: string;
        children?: CompiledLayoutNode[];
    }

    /** Compiled layout tree: update() re-solves only when size changes; rect/inner reuse cached objects. */
    class Layout {
        constructor(root: CompiledLayoutNode);
        /** Re-solves if (width, height) changed; returns false with zero allocations when unchanged. */
        update(width: number, height: number): boolean;
        /** Outer border box for node id; returns the same object updated in place. */
        rect(id: string): Readonly<Rect>;
        /** Inner content box (inside border and padding) for node id. */
        inner(id: string): Readonly<Rect>;
    }

    /** Column specification for TableView. */
    interface TableViewColumn {
        key?: string;
        title?: string;
        width?: number | LayoutSize;
        align?: "left" | "right";
        style?: Paint;
        styleBy?: Record<string, Style>;
        progress?: boolean;
    }

    /** Retained scroll and selection state for Surface.table. */
    class TableView {
        constructor(spec: { columns: TableViewColumn[]; head?: Paint; selected?: Paint });
        offset: number;
        selected: number;
        /** Moves selection by delta within 0..count-1 and keeps it inside the viewport. */
        move(delta: number, count: number): void;
    }

    /** Retained filter, scroll and selection state for Surface.list. */
    class ListView {
        constructor(spec?: { selected?: Paint; match?: Paint; multiple?: boolean });
        offset: number;
        selected: number;
        /** Fuzzy-filters items in C keeping match positions; returns the match count. */
        filter(items: ArrayLike<string>, query: string): number;
        /** Moves selection by delta and adjusts offset. */
        move(delta: number): void;
    }

    /** Bounded append-only styled text buffer with wrap cache, filter and incremental markdown. */
    class TextBuffer implements Disposable {
        constructor(options?: { maxLines?: number; maxBytes?: number; wrap?: "word" | "char" | "none"; markdown?: boolean });
        append(chunk: string, style?: Paint): void;
        /** Shows only lines containing needle with optional hit highlight; "" clears the filter. */
        filter(needle: string, hit?: Paint): number;
        scrollBy(lines: number): void;
        follow: boolean;
        clear(): void;
        readonly lines: number;
        close(): void;
        readonly closed: boolean;
        [Symbol.dispose](): void;
    }

    /** Immediate-mode cell drawing target with borrow guard and optional linear a11y mode. */
    class Surface implements Disposable {
        constructor(width: number, height: number, options?: { ambiguousWide?: boolean; linear?: boolean });
        readonly width: number;
        readonly height: number;
        clear(style?: Paint): void;
        resize(width: number, height: number): void;
        fill(rect: Rect, ch: string, style?: Paint): void;
        /** Draws string or number at (x, y) and returns the next column. */
        text(x: number, y: number, value: string | number, style?: Paint, clip?: Rect): number;
        /** Word-wraps value into rect starting at scroll; returns total wrapped line count. */
        paragraph(rect: Rect, value: string, style?: Paint, scroll?: number): number;
        box(rect: Rect, title?: string | null, style?: Paint): void;
        /** Reads only visible rows of rows; surface is borrow-guarded during JS reads. */
        table(rect: Rect, rows: ArrayLike<ArrayLike<Cell> | Record<string, Cell>>, view: TableView): void;
        /** Reads only visible items of items with fuzzy match highlighting; borrow-guarded. */
        list(rect: Rect, items: ArrayLike<string>, view: ListView): void;
        view(rect: Rect, buffer: TextBuffer): void;
        /** Draws editor with optional prompt inside rect and places the surface cursor. */
        input(rect: Rect, editor: lineedit.Editor, prompt?: string, style?: Paint): void;
        progress(rect: Rect, fraction: number, style?: Paint): void;
        spinner(x: number, y: number, tick: number, style?: Paint): void;
        cursor(x: number, y: number): void;
        /** Renders cells (or linear lines) as a string with SGR per profile. */
        toString(options?: { profile?: TermProfile; trimEnd?: boolean }): string;
        close(): void;
        readonly closed: boolean;
        [Symbol.dispose](): void;
    }

    /** Terminal screen differ; top-level alias of grid.Screen. */
    class Screen implements Disposable {
        constructor(width: number, height: number, options?: { ambiguousWide?: boolean });
        readonly width: number;
        readonly height: number;
        render(grid: grid.Grid | Surface, options?: GridRenderOptions): string;
        renderInto(grid: grid.Grid | Surface, out: Uint8Array, options?: GridRenderOptions): number;
        present(surface: grid.Grid | Surface, tty: tty.Tty, options?: GridRenderOptions): Promise<void> | null;
        resize(width: number, height: number): void;
        invalidate(): void;
        front(): grid.Grid;
        close(): void;
        readonly closed: boolean;
        [Symbol.dispose](): void;
    }

    /** Handlers passed to App. */
    interface Handlers {
        draw(s: Surface, frame: Frame): void;
        event?(ev: InputEvent, frame: Frame): void;
    }

    /** Frame state passed to App draw and event handlers. */
    interface Frame {
        readonly width: number;
        readonly height: number;
        readonly mode: "screen" | "linear";
        readonly tick: number;
        readonly app: App<any>;
    }

    /** Modal prompt spec for App.prompt. */
    type AppPromptSpec<T = any> =
        | { type: "confirm"; message: string; default?: boolean }
        | { type: "text"; message: string; default?: string }
        | { type: "password"; message: string; mask?: string }
        | { type: "number"; message: string; default?: number }
        | { type: "select"; message: string; choices: (string | prompt.Choice<T>)[] };

    /** Full-screen or linear TUI loop owning tty modes, resize, fps-capped redraw and restore. */
    class App<R = void> implements AsyncDisposable {
        constructor(handlers: Handlers, options?: { altScreen?: boolean; mouse?: boolean; paste?: boolean; fps?: number; tick?: number; signal?: AbortSignal; a11y?: boolean; tty?: tty.Tty });
        /** Runs the app loop until exit() or throw; restores terminal on completion. */
        run(): Promise<R>;
        /** Requests a coalesced redraw capped at fps. */
        invalidate(): void;
        /** Stops the loop and resolves run() with value. */
        exit(value?: R): void;
        /** Shows a modal prompt inside rect (or line fallback in linear mode). */
        prompt<T = any>(spec: AppPromptSpec<T>, rect?: Rect): Promise<T>;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
