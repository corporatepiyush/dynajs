// tests/types/unicode: compile-time contract of src/modules/unicode/unicode.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError proven by tests/types/test_types_unicode_probe.js.
import { width, charWidth, countGraphemes, graphemes, slice, truncate, pad, wrap, unicodeVersion } from "dyna:unicode";
import type { WidthOptions, MeasureOptions, TruncateOptions, PadOptions, WrapOptions } from "dyna:unicode";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

assert<Eq<typeof unicodeVersion, "18.0.0">>();
const w: number = width("a中");
width(new Uint8Array(2), { ambiguous: 2, tabSize: 4, multiline: true });
width(new ArrayBuffer(2));
width(new SharedArrayBuffer(2));
// @ts-expect-error text is a string or a byte view (TypeError)
width(5);
// @ts-expect-error ambiguous is 1 or 2 (RangeError)
width("a", { ambiguous: 3 });
const cw: 0 | 1 | 2 = charWidth(0x41, { ambiguous: 2 });
// @ts-expect-error a code point is a number (RangeError on NaN)
charWidth("a");
const n: number = countGraphemes("abc");
const g: string[] = graphemes("abc");
// @ts-expect-error graphemes takes a string (TypeError)
graphemes(new Uint8Array(1));
const s: string = slice("abc", 1, 2, { tabSize: 8 });
slice("abc");
// @ts-expect-error start is a number (RangeError)
slice("abc", "x");
const to: TruncateOptions = { position: "middle", ellipsis: "..." };
truncate("abc", 2, to);
// @ts-expect-error position is end, start or middle (RangeError)
truncate("abc", 2, { position: "left" });
// @ts-expect-error columns is required (RangeError)
truncate("abc");
const po: PadOptions = { align: "center", fill: "." };
pad("a", 3, po);
// @ts-expect-error align is left, right or center (RangeError)
pad("a", 3, { align: "middle" });
const wo: WrapOptions = { hard: true, trim: true };
const lines: string[] = wrap("a b", 1, wo);
// @ts-expect-error wrap takes a string (TypeError)
wrap(new Uint8Array(1), 3);
const mo: MeasureOptions = { multiline: true };
const wi: WidthOptions = { ambiguous: 1, tabSize: 0 };
assert<Eq<ReturnType<typeof width>, number>>();
void [w, cw, n, g, s, lines, mo, wi];
