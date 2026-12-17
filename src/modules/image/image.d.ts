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
 * Async execution (`toBuffer`, `raw`, `metadata`, `decode`, `encode`, `pHash`, `dHash`, `stripMetadata`)
 * runs off-thread on the worker pool via `dyn_fiber_start` (`DYN_OFFLOAD_CPU`).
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
        input: Uint8Array | Image;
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
    class Image {
        constructor(input: Uint8Array, opts?: OpenOptions);
        static fromRaw(data: Uint8Array, opts: RawImageOptions): Image;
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
        dispose(): void;
    }

    /** Create an image pipeline from encoded bytes (or raw pixels with `{ raw }`). */
    function open(input: Uint8Array, opts?: OpenOptions): Image;

    /** Create an image pipeline directly from raw interleaved pixel bytes. */
    function fromRaw(data: Uint8Array, opts: RawImageOptions): Image;

    /** Inspect container header, dimensions, EXIF and ICC metadata without full pixel decode when supported. */
    function metadata(input: Uint8Array): Promise<ImageMetadata>;

    /** Decode an encoded image buffer (PNG/JPEG/WebP-VP8L/GIF/BMP/TIFF) into raw RGBA/CMYK pixels. */
    function decode(input: Uint8Array): Promise<RawPixels>;

    /** Encode raw pixels directly into `png`, `jpeg`, `webp`, `gif`, `bmp`, `tiff`, or `raw`. */
    function encode(raw: RawPixelsInput, format: ImageFormat, opts?: FormatOptions): Promise<Uint8Array>;

    /** Compute 64-bit 2D DCT perceptual hash as 16 lowercase hex characters. */
    function pHash(input: Uint8Array | RawPixelsInput): Promise<string>;

    /** Compute 64-bit horizontal gradient difference hash as 16 lowercase hex characters. */
    function dHash(input: Uint8Array | RawPixelsInput): Promise<string>;

    /** Compute bit Hamming distance (0..64) between two 64-bit hex strings, bigints, or 8-byte views. */
    function hammingDistance(a: string | bigint | Uint8Array, b: string | bigint | Uint8Array): number;

    /** Strip ancillary metadata segments (EXIF, ICC, XMP, text chunks) from an encoded container. */
    function stripMetadata(input: Uint8Array): Promise<Uint8Array>;
}
