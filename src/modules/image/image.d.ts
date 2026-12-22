/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:image
/**
 * dyna:image -- High-throughput image processing pipeline (Sharp / libvips class):
 * native codecs for PNG, JPEG, WebP (VP8L lossless), GIF, BMP, TIFF, and AVIF container metadata;
 * SIMD-accelerated separable Lanczos3 / Lanczos2 / Bicubic / Mitchell / Bilinear / Nearest resampling;
 * crop, ortho/arbitrary rotate, EXIF autoOrient, flip/flop, affine warp, colorspace conversions
 * (`srgb`, `linear-rgb`, `grayscale`, `cmyk`, `lab`, `hsl`), Gaussian blur, unsharp mask sharpen,
 * Huang O(1) histogram median filter, Porter-Duff/blend compositing, EXIF/ICC preservation/stripping,
 * and `pHash`/`dHash` perceptual hashing + Hamming distance.
 *
 * Async execution (`toBuffer`, `raw`, `metadata`, `decode`, `encode`, `pHash`, `dHash`, `stripMetadata`,
 * and all 27 vision/pixel kernels) runs off-thread on the global worker pool (`DYN_OFFLOAD_CPU`) and returns `Promise`.
 * Rounding: u8 vision kernels round half-up (`floor(x + 0.5)`), unlike `dyna:simd` `f32ToU8` (half-to-even).
 */
declare module "dyna:image" {
    /** Supported encoded image formats and raw pixel target. */
    type ImageFormat = "png" | "jpeg" | "webp" | "gif" | "bmp" | "tiff" | "avif" | "raw";

    /** Resize fit strategies. */
    type FitMode = "cover" | "contain" | "fill" | "inside" | "outside";

    /** Resampling interpolation kernels. */
    type ResampleKernel = "lanczos3" | "lanczos2" | "bicubic" | "mitchell" | "bilinear" | "nearest";

    /** Supported pixel color spaces. */
    type ColorSpace = "srgb" | "linear-rgb" | "grayscale" | "cmyk" | "lab" | "hsl";

    /** Compositing Porter-Duff / blend modes. */
    type BlendMode = "over" | "in" | "out" | "atop" | "xor" | "dest-over" | "multiply" | "screen" | "add";

    /** Color specification as CSS hex `#RRGGBB`/`#RRGGBBAA`, integer `0xRRGGBBAA`, or `[r, g, b, a?]`. */
    type ColorSpec = string | number | readonly [number, number, number] | readonly [number, number, number, number];

    /** Raw pixel buffer descriptor for raw input or `encode`. */
    interface RawImageOptions {
        width: number;
        height: number;
        channels: 1 | 2 | 3 | 4;
        colorspace?: ColorSpace;
    }

    /** Options when opening an image from bytes or raw pixel buffer. */
    interface OpenOptions {
        raw?: RawImageOptions;
    }

    /** Options for `resize`. */
    interface ResizeOptions {
        width?: number;
        height?: number;
        fit?: FitMode;
        kernel?: ResampleKernel;
        background?: ColorSpec;
        position?: "center" | "top" | "bottom" | "left" | "right";
        linearLight?: boolean;
    }

    /** Region specification for `extract`. */
    interface ExtractOptions {
        left: number;
        top: number;
        width: number;
        height: number;
    }

    /** Options for arbitrary-angle `rotate`. */
    interface RotateOptions {
        background?: ColorSpec;
        kernel?: ResampleKernel;
    }

    /** Options for 2D `affine` transformation. */
    interface AffineOptions {
        background?: ColorSpec;
        kernel?: ResampleKernel;
        tx?: number;
        ty?: number;
        width?: number;
        height?: number;
    }

    /** Options for unsharp-mask `sharpen`. */
    interface SharpenOptions {
        sigma?: number;
        flat?: number;
        jagged?: number;
    }

    /** Composite overlay layer descriptor. */
    interface CompositeLayer {
        input: ByteSource | Image;
        left?: number;
        top?: number;
        blend?: BlendMode;
        opacity?: number;
        tile?: boolean;
    }

    /** Encoder options shared across PNG, JPEG, WebP, TIFF, GIF, BMP. */
    interface FormatOptions {
        quality?: number;
        compressionLevel?: number;
        lossless?: boolean;
        nearLossless?: number;
        effort?: number;
        stripMetadata?: boolean;
        chromaSubsampling?: "4:2:0" | "4:4:4";
    }

    /** Output options for `toBuffer`. */
    interface ToBufferOptions {
        resolveWithObject?: boolean;
    }

    /** Parsed image container and EXIF/ICC metadata. */
    interface ImageMetadata {
        format: ImageFormat | "unknown";
        width: number;
        height: number;
        channels: number;
        depth: number;
        pages: number;
        orientation: number;
        density: number;
        hasAlpha: boolean;
        isLossless: boolean;
        space: ColorSpace;
        exif?: Uint8Array;
        icc?: Uint8Array;
        make?: string;
        model?: string;
        software?: string;
        datetime?: string;
    }

    /** Decoded contiguous pixel buffer and geometry. */
    interface RawPixels {
        width: number;
        height: number;
        channels: 1 | 2 | 3 | 4;
        colorspace: ColorSpace;
        data: Uint8Array;
    }

    /** Pixel input accepted by `encode` / hash functions. */
    interface RawPixelsInput {
        data: Uint8Array;
        width: number;
        height: number;
        channels?: 1 | 2 | 3 | 4;
        colorspace?: ColorSpace;
    }

    /** Fluent demand-driven image pipeline; operations are applied off-thread in `toBuffer()`/`raw()`. */
    class Image implements DynResource {
        constructor(input: ByteSource, opts?: OpenOptions);
        readonly closed: boolean;
        static fromRaw(data: ByteSource, opts: RawImageOptions): Image;
        clone(): Image;
        resize(width: number, height?: number, opts?: ResizeOptions): this;
        resize(opts: ResizeOptions): this;
        extract(region: ExtractOptions): this;
        rotate(angle?: number, opts?: RotateOptions): this;
        autoOrient(): this;
        flip(): this;
        flop(): this;
        affine(matrix: readonly [number, number, number, number], opts?: AffineOptions): this;
        toColorspace(space: ColorSpace): this;
        blur(sigma?: number): this;
        sharpen(sigmaOrOpts?: number | SharpenOptions): this;
        median(size?: number): this;
        composite(layers: readonly CompositeLayer[]): this;
        keepMetadata(keep?: boolean): this;
        stripMetadata(): this;
        png(opts?: FormatOptions): this;
        jpeg(opts?: FormatOptions): this;
        webp(opts?: FormatOptions): this;
        gif(opts?: FormatOptions): this;
        bmp(opts?: FormatOptions): this;
        tiff(opts?: FormatOptions): this;
        toFormat(format: ImageFormat, opts?: FormatOptions): this;
        raw(): Promise<RawPixels>;
        toBuffer(): Promise<Uint8Array>;
        toBuffer(opts: ToBufferOptions): Promise<Uint8Array | { data: Uint8Array; info: ImageMetadata }>;
        metadata(): Promise<ImageMetadata>;
        pHash(): Promise<string>;
        dHash(): Promise<string>;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Create an image pipeline from encoded bytes (or raw pixels with `{ raw }`). */
    function open(input: ByteSource, opts?: OpenOptions): Image;

    /** Create an image pipeline directly from raw interleaved pixel bytes. */
    function fromRaw(data: ByteSource, opts: RawImageOptions): Image;

    /** Inspect container header, dimensions, EXIF and ICC metadata without full pixel decode when supported. */
    function metadata(input: ByteSource): Promise<ImageMetadata>;

    /** Decode an encoded image buffer (PNG/JPEG/WebP-VP8L/GIF/BMP/TIFF) into raw RGBA/CMYK pixels. */
    function decode(input: ByteSource): Promise<RawPixels>;

    /** Encode raw pixels directly into `png`, `jpeg`, `webp`, `gif`, `bmp`, `tiff`, or `raw`. */
    function encode(raw: RawPixelsInput, format: ImageFormat, opts?: FormatOptions): Promise<Uint8Array>;

    /** Compute 64-bit 2D DCT perceptual hash as 16 lowercase hex characters. */
    function pHash(input: ByteSource | RawPixelsInput): Promise<string>;

    /** Compute 64-bit horizontal gradient difference hash as 16 lowercase hex characters. */
    function dHash(input: ByteSource | RawPixelsInput): Promise<string>;

    /** Compute bit Hamming distance (0..64) between two 64-bit hex strings, bigints, or 8-byte views. */
    function hammingDistance(a: string | bigint | ByteSource, b: string | bigint | ByteSource): number;

    /** Strip ancillary metadata segments (EXIF, ICC, XMP, text chunks) from an encoded container. */
    function stripMetadata(input: ByteSource): Promise<Uint8Array>;
    /** Otsu threshold of a 256-bin Uint32Array histogram: the bin maximising between-class variance (lowest on ties, 0 when empty or one bin). */
    function otsuThreshold(hist: Uint32Array): number;
    /** Sobel gradient magnitude sqrt(gx^2 + gy^2) of a width*height Uint8Array or Float32Array into out (Float32Array) on the worker pool, edges clamped. */
    function sobelMagnitude(out: Float32Array, src: Uint8Array | Float32Array, width: number, height: number): Promise<Float32Array>;

    /** Gradient direction atan2(gy, gx) in radians per pixel from the Sobel taps on the worker pool; edges clamp. */
    function gradientDirection(out: Float32Array, src: Uint8Array | Float32Array, width: number, height: number): Promise<Float32Array>;
    /** Canny edges of a Uint8Array (Sobel, 4-direction non-maximum suppression, hysteresis from 8-connected strong pixels) on the worker pool; out is 255 on edges, thresholds are gradient magnitudes 0..1500. */
    function cannyEdges(out: Uint8Array, src: Uint8Array, width: number, height: number, low: number, high: number): Promise<Uint8Array>;
    /** Harris corner response det(M) - k * trace(M)^2 over a (2r+1)^2 window of Sobel structure-tensor sums (k 0.04, radius 1 by default) on the worker pool. */
    function harrisResponse(out: Float32Array, src: Uint8Array | Float32Array, width: number, height: number, k?: number, radius?: number): Promise<Float32Array>;
    /** Shi-Tomasi corner response: the smaller eigenvalue of the structure tensor over a (2r+1)^2 window (radius 1 by default) on the worker pool. */
    function shiTomasiResponse(out: Float32Array, src: Uint8Array | Float32Array, width: number, height: number, radius?: number): Promise<Float32Array>;
    /** FAST corners on the 16-pixel circle on the worker pool: 255 where at least `arc` (9..16, default 9) contiguous pixels are all brighter or all darker by more than threshold; the 3-pixel border is 0. */
    function fastCorners(out: Uint8Array, src: Uint8Array, width: number, height: number, threshold: number, arc?: number): Promise<Uint8Array>;
    /** Square-element grayscale morphology on the worker pool: "erode", "dilate", "open" or "close" with radius 0..255; the border is ignored. */
    function morphology(out: Uint8Array, src: Uint8Array, width: number, height: number, op: "erode" | "dilate" | "open" | "close", radius: number): Promise<Uint8Array>;
    /** Labels nonzero pixels 1..count in raster order of first appearance (connectivity 4 or 8, default 8) on the worker pool and returns count; background is 0. */
    function connectedComponents(labels: Uint32Array, src: Uint8Array, width: number, height: number, connectivity?: 4 | 8): Promise<number>;
    /** Per label 1..count five Uint32 values at stats[5 * (label - 1)] on the worker pool: area, minX, minY, maxX, maxY. */
    function componentStats(stats: Uint32Array, labels: Uint32Array, width: number, height: number, count: number): Promise<Uint32Array>;
    /** Exact Euclidean distance of each nonzero pixel to the nearest zero pixel on the worker pool (0 on background; Infinity when there is no background). */
    function distanceTransform(out: Float32Array, src: Uint8Array, width: number, height: number): Promise<Float32Array>;
    /** out = 255 where src exceeds the threshold of its in-image (2r+1)^2 window on the worker pool: "mean" uses mean - param, "sauvola" mean * (1 + param * (std / 128 - 1)). */
    function adaptiveThreshold(out: Uint8Array, src: Uint8Array, width: number, height: number, radius: number, param: number, method: "mean" | "sauvola"): Promise<Uint8Array>;
    /** Histogram-equalization table from a 256-bin Uint32Array histogram; the identity for fewer than two used levels. */
    function equalizeHistLut(lut: Uint8Array, hist: Uint32Array): Uint8Array;
    /** Contrast-limited adaptive histogram equalization on the worker pool: per-tile clipped tables (tiles 1..64 per axis, clipLimit >= 1) blended bilinearly. */
    function clahe(out: Uint8Array, src: Uint8Array, width: number, height: number, tileCols: number, tileRows: number, clipLimit: number): Promise<Uint8Array>;
    /** IoU of every box pair on the worker pool; boxes are [x1, y1, x2, y2] float32 quadruples and out holds a.length / 4 * b.length / 4 values. */
    function iouMatrix(out: Float32Array, a: Float32Array, b: Float32Array): Promise<Float32Array>;
    /** Greedy non-maximum suppression (max 65536 boxes) on the worker pool: writes kept indices (best score first, ties by lower index) and returns how many; suppresses IoU above the threshold. */
    function nms(keep: Uint32Array, boxes: Float32Array, scores: Float32Array, iouThreshold: number): Promise<number>;
    /** Zero-mean normalized cross-correlation (max 2^28 ow*oh*tw*th ops) of tmpl where it fits on the worker pool; 0 for flat patches. */
    function templateMatchNcc(out: Float32Array, src: Uint8Array, srcWidth: number, srcHeight: number, tmpl: Uint8Array, tmplWidth: number, tmplHeight: number): Promise<Float32Array>;
    /** Mean squared difference of two equal-length Uint8Arrays (exact) or Float32Arrays on the worker pool. */
    function mse(a: Uint8Array | Float32Array, b: Uint8Array | Float32Array): Promise<number>;
    /** Peak signal-to-noise ratio 10 * log10(maxValue^2 / mse) (maxValue 255 by default) on the worker pool; Infinity for equal inputs. */
    function psnr(a: Uint8Array | Float32Array, b: Uint8Array | Float32Array, maxValue?: number): Promise<number>;
    /** Mean structural similarity of two Uint8Array images over all fully inside odd windows (3..63, default 7) on the worker pool. */
    function ssim(a: Uint8Array, b: Uint8Array, width: number, height: number, window?: number): Promise<number>;
    /** Samples src at M * (x, y, 1) (Float64Array(9) dst->src; bilinear, fill outside) on the worker pool; out has the kind of src. */
    function warpPerspective(out: Uint8Array | Float32Array, src: Uint8Array | Float32Array, srcWidth: number, srcHeight: number, dstWidth: number, dstHeight: number, matrix: Float64Array, fill?: number): Promise<Uint8Array | Float32Array>;
    /** Bilinear lookup of src at (mapX[i], mapY[i]) for each out pixel on the worker pool; coordinates outside the image (or NaN) give fill. */
    function remap(out: Uint8Array | Float32Array, src: Uint8Array | Float32Array, srcWidth: number, srcHeight: number, dstWidth: number, dstHeight: number, mapX: Float32Array, mapY: Float32Array, fill?: number): Promise<Uint8Array | Float32Array>;
    /** One Gaussian-pyramid level on the worker pool: 5-tap binomial blur then every second pixel; out is ceil(width / 2) * ceil(height / 2) and has the kind of src. */
    function pyrDown(out: Uint8Array | Float32Array, src: Uint8Array | Float32Array, width: number, height: number): Promise<Uint8Array | Float32Array>;
    /** Edge-preserving bilateral filter of a Uint8Array with a (2r+1)^2 window (radius 1..15) clipped to the image on the worker pool. */
    function bilateralFilter(out: Uint8Array, src: Uint8Array, width: number, height: number, radius: number, sigmaSpace: number, sigmaColor: number): Promise<Uint8Array>;
    /** Guided filter (He et al.) of src by a guide, both Uint8Array or Float32Array, with in-image window means of radius 0..1023 and regularizer eps on the worker pool. */
    function guidedFilter(out: Float32Array, guide: Uint8Array | Float32Array, src: Uint8Array | Float32Array, width: number, height: number, radius: number, eps: number): Promise<Float32Array>;
    /** Per pixel [H in degrees 0..360, S, V in 0..1] from interleaved RGB bytes on the worker pool. */
    function rgbToHsv(out: Float32Array, rgb: Uint8Array): Promise<Float32Array>;
    /** Interleaved RGB bytes from [H, S, V] triples (hue wraps, S and V clamp) on the worker pool. */
    function hsvToRgb(out: Uint8Array, hsv: Float32Array): Promise<Uint8Array>;
    /** BT.601 full-range YCbCr from interleaved RGB bytes, in fixed point on the worker pool. */
    function rgbToYCbCr(out: Uint8Array, rgb: Uint8Array): Promise<Uint8Array>;
    /** Interleaved RGB bytes from BT.601 full-range YCbCr, in fixed point, saturated on the worker pool. */
    function yCbCrToRgb(out: Uint8Array, ycbcr: Uint8Array): Promise<Uint8Array>;
}
