/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:unicode
/** dyna:unicode — Unicode 18 grapheme clusters (UAX #29) and terminal columns (UAX #11, emoji); invalid UTF-8 and lone surrogates read as U+FFFD.
 *  Pure sync, no I/O, any text length on the calling thread; the interrupt (timeout) is polled every 1 MiB and throws. */
declare module "dyna:unicode" {
    /** Columns per cluster: 0 for Mn Me Cf (not U+00AD) Cc Zl Zp and Hangul V/T, 2 for East Asian W/F and emoji presentation (U+FE0F, modifiers, ZWJ, flag pairs), else 1.
     *  U+FE0E narrows an emoji-presentation base; U+FFFD and East Asian Ambiguous count `ambiguous` columns; an option key the function does not take is a TypeError. */
    interface WidthOptions {
        /** Columns of East Asian Ambiguous characters and of U+FFFD; default 1. */
        ambiguous?: 1 | 2;
        /** A tab advances to the next multiple of this from column 0; 0..256, 0 makes a tab zero columns; default 8. */
        tabSize?: number;
    }
    /** Options of `width`. */
    interface MeasureOptions extends WidthOptions {
        /** A line feed restarts the column and the result is the widest line (default false: line feeds add 0). */
        multiline?: boolean;
    }
    /** Options of `truncate`. */
    interface TruncateOptions extends WidthOptions {
        /** Which part is cut; default "end". */
        position?: "end" | "start" | "middle";
        /** Marker counted in the columns, itself cut when wider than `columns`; default "…". */
        ellipsis?: string;
    }
    /** Options of `pad`. */
    interface PadOptions extends WidthOptions {
        /** Where the text sits; center puts the extra column on the right; default "left". */
        align?: "left" | "right" | "center";
        /** One grapheme of width 1 that stays separate from a copy of itself, else RangeError; default " ". */
        fill?: string;
    }
    /** Options of `wrap`. */
    interface WrapOptions extends WidthOptions {
        /** Cut words wider than the line at grapheme boundaries (default false: such a word overflows its own line). */
        hard?: boolean;
        /** Trim leading and trailing blanks of every line (default false; blanks at a soft break are dropped, a paragraph's last ones are kept even past columns). */
        trim?: boolean;
    }

    /** The Unicode version of every table. */
    const unicodeVersion: "18.0.0";
    /** Columns of the text: a string or UTF-8 bytes (1-byte view, ArrayBuffer, SharedArrayBuffer copied first); TypeError for other input, RangeError for bad options.
     *  A tab advances to the next multiple of tabSize; line feeds add 0 unless multiline. */
    function width(text: string | ByteSource | SharedArrayBuffer, options?: MeasureOptions): number;
    /** Columns of one code point 0..0x10FFFF (RangeError beyond; surrogates read as U+FFFD): 0, 1 or 2. */
    function charWidth(codePoint: number, options?: Pick<WidthOptions, "ambiguous">): 0 | 1 | 2;
    /** Number of extended grapheme clusters (same input as `width`); a CR LF pair is one. */
    function countGraphemes(text: string | ByteSource | SharedArrayBuffer): number;
    /** The extended grapheme clusters in order; RangeError above 16777216 clusters (use countGraphemes or slice). */
    function graphemes(text: string): string[];
    /** The clusters wholly inside columns [start, end): a wide cluster crossing an edge is dropped, zero-width ones at start are kept, at end dropped.
     *  end defaults to Infinity; RangeError unless each bound is an integer 0..2^53-1 or Infinity. */
    function slice(text: string, start?: number, end?: number, options?: WidthOptions): string;
    /** The text when it fits `columns` (integer 0..16777216, else RangeError), else cut with the ellipsis to at most `columns` wide.
     *  Never split inside a cluster. Kept parts are picked by input columns, then shortened until width() of the result, tabs expanded in place, fits. */
    function truncate(text: string, columns: number, options?: TruncateOptions): string;
    /** The text padded with `fill` to `columns` (integer 0..16777216, else RangeError); unchanged when already as wide.
     *  Extra fill replaces a column lost when a mark of the text joins it; left fill is cut where a TAB would overflow, rest on right. */
    function pad(text: string, columns: number, options?: PadOptions): string;
    /** Greedy word wrap at `columns` (integer 1..16777216, else RangeError) at blanks (not NBSP) and line feeds, one entry per line; RangeError above 16777216 lines.
     *  A cluster wider than `columns` stands alone on its line. */
    function wrap(text: string, columns: number, options?: WrapOptions): string[];
}
