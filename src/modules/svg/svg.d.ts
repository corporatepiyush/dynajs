/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:svg
/** dyna:svg — SVG 1.1 to PNG or non-premultiplied RGBA8 (rows top-down), native, 4x supersampled AA; async only: input copied, rendered on the io pool
 *  (one per thread, FIFO beyond; --io-threads 0: inline), settled on the loop. Every failure rejects: TypeError for bad input/option type/no <svg>. */
declare module "dyna:svg" {
    /** Render options; out-of-range: RangeError. Limits: 64 Mpx output, 200000 nodes (and others) reject RangeError; nesting > 1024 is not drawn.
     *  Supported: shapes, paths, transforms, viewBox, units, gradients, patterns, clip/mask, markers, use/symbol, switch, CSS, bitmap-font text, filters. */
    interface RenderOptions {
        /** Output px, integer 1..65536; one alone keeps the aspect ratio; neither = the document's own size. */
        width?: number;
        /** As width. */
        height?: number;
        /** Extra uniform scale, > 0 and <= 65536; default 1. */
        scale?: number;
        /** Fill under the drawing: "#RRGGBB" / "#RRGGBBAA" ("#" optional) or integer 0xRRGGBBAA; default transparent. */
        background?: string | number;
    }
    /** Renders `svg` (the document text, or its UTF-8 bytes) to a PNG image: 8-bit RGBA, non-interlaced, zlib-compressed.
     *  Images only from data: URIs (PNG, JPEG, SVG); external files are never read (such an href draws nothing). */
    function render(svg: string | Uint8Array, opts?: RenderOptions): Promise<Uint8Array>;
    /** Renders `svg` to raw pixels: `data` holds width*height*4 bytes, non-premultiplied RGBA, row-major from the top-left. Also supported:
     *  preserveAspectRatio, nested <svg>, opacity, gradient spread modes, text tspan/textPath/rotate/anchors, CSS <style>/inline/selectors. */
    function renderRGBA(svg: string | Uint8Array, opts?: RenderOptions): Promise<{ width: number; height: number; data: Uint8Array }>;
}
