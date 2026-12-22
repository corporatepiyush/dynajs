//@dts-block dyna:canvas
declare module "dyna:canvas" {
    export type CanvasFillRule = "nonzero" | "evenodd";
    export type CanvasLineCap = "butt" | "round" | "square";
    export type CanvasLineJoin = "miter" | "round" | "bevel";
    export type CanvasTextAlign = "start" | "end" | "left" | "right" | "center";
    export type CanvasTextBaseline = "top" | "hanging" | "middle" | "alphabetic" | "ideographic" | "bottom";
    export type CanvasDirection = "ltr" | "rtl" | "inherit";
    export type ImageSmoothingQuality = "low" | "medium" | "high";
    export type GlobalCompositeOperation =
        | "source-over" | "source-in" | "source-out" | "source-atop"
        | "destination-over" | "destination-in" | "destination-out" | "destination-atop"
        | "lighter" | "copy" | "xor"
        | "multiply" | "screen" | "overlay" | "darken" | "lighten"
        | "color-dodge" | "color-burn" | "hard-light" | "soft-light"
        | "difference" | "exclusion" | "hue" | "saturation" | "color" | "luminosity";

    export interface DOMPointInit {
        x?: number;
        y?: number;
        z?: number;
        w?: number;
    }

    export interface DOMMatrix2DInit {
        a?: number; b?: number; c?: number; d?: number; e?: number; f?: number;
        m11?: number; m12?: number; m21?: number; m22?: number; m41?: number; m42?: number;
    }

    export class DOMPointReadOnly {
        constructor(x?: number, y?: number, z?: number, w?: number);
        readonly x: number;
        readonly y: number;
        readonly z: number;
        readonly w: number;
        matrixTransform(matrix?: DOMMatrixReadOnly | DOMMatrix2DInit): DOMPoint;
    }

    export class DOMPoint extends DOMPointReadOnly {
        constructor(x?: number, y?: number, z?: number, w?: number);
        x: number;
        y: number;
        z: number;
        w: number;
    }

    export class DOMRectReadOnly {
        constructor(x?: number, y?: number, width?: number, height?: number);
        readonly x: number;
        readonly y: number;
        readonly width: number;
        readonly height: number;
        readonly top: number;
        readonly right: number;
        readonly bottom: number;
        readonly left: number;
    }

    export class DOMRect extends DOMRectReadOnly {
        constructor(x?: number, y?: number, width?: number, height?: number);
        x: number;
        y: number;
        width: number;
        height: number;
    }

    export class DOMQuad {
        constructor(p1?: DOMPointInit, p2?: DOMPointInit, p3?: DOMPointInit, p4?: DOMPointInit);
        readonly p1: DOMPoint;
        readonly p2: DOMPoint;
        readonly p3: DOMPoint;
        readonly p4: DOMPoint;
        getBounds(): DOMRect;
    }

    export class DOMMatrixReadOnly {
        constructor(init?: string | number[] | DOMMatrix2DInit);
        readonly a: number; readonly b: number; readonly c: number;
        readonly d: number; readonly e: number; readonly f: number;
        readonly m11: number; readonly m12: number; readonly m13: number; readonly m14: number;
        readonly m21: number; readonly m22: number; readonly m23: number; readonly m24: number;
        readonly m31: number; readonly m32: number; readonly m33: number; readonly m34: number;
        readonly m41: number; readonly m42: number; readonly m43: number; readonly m44: number;
        readonly is2D: boolean;
        readonly isIdentity: boolean;
        translate(tx?: number, ty?: number, tz?: number): DOMMatrix;
        scale(sx?: number, sy?: number, sz?: number, ox?: number, oy?: number, oz?: number): DOMMatrix;
        rotate(rx?: number, ry?: number, rz?: number): DOMMatrix;
        multiply(other?: DOMMatrixReadOnly | DOMMatrix2DInit): DOMMatrix;
        inverse(): DOMMatrix;
        skewX(sx?: number): DOMMatrix;
        skewY(sy?: number): DOMMatrix;
        flipX(): DOMMatrix;
        flipY(): DOMMatrix;
        toFloat32Array(): Float32Array;
        toFloat64Array(): Float64Array;
        transformPoint(point?: DOMPointInit): DOMPoint;
        toString(): string;
        static fromMatrix(other?: DOMMatrixReadOnly | DOMMatrix2DInit): DOMMatrix;
    }

    export class DOMMatrix extends DOMMatrixReadOnly {
        constructor(init?: string | number[] | DOMMatrix2DInit);
        a: number; b: number; c: number; d: number; e: number; f: number;
        m11: number; m12: number; m13: number; m14: number;
        m21: number; m22: number; m23: number; m24: number;
        m31: number; m32: number; m33: number; m34: number;
        m41: number; m42: number; m43: number; m44: number;
        translateSelf(tx?: number, ty?: number, tz?: number): this;
        scaleSelf(sx?: number, sy?: number, sz?: number, ox?: number, oy?: number, oz?: number): this;
        rotateSelf(rx?: number, ry?: number, rz?: number): this;
        multiplySelf(other?: DOMMatrixReadOnly | DOMMatrix2DInit): this;
        invertSelf(): this;
        skewXSelf(sx?: number): this;
        skewYSelf(sy?: number): this;
    }

    export class Path2D {
        constructor(path?: Path2D | string);
        moveTo(x: number, y: number): void;
        lineTo(x: number, y: number): void;
        quadraticCurveTo(cpx: number, cpy: number, x: number, y: number): void;
        bezierCurveTo(cp1x: number, cp1y: number, cp2x: number, cp2y: number, x: number, y: number): void;
        closePath(): void;
        rect(x: number, y: number, w: number, h: number): void;
        roundRect(x: number, y: number, w: number, h: number, radii?: number | number[]): void;
        arc(x: number, y: number, radius: number, startAngle: number, endAngle: number, counterclockwise?: boolean): void;
        arcTo(x1: number, y1: number, x2: number, y2: number, radius: number): void;
        ellipse(x: number, y: number, rx: number, ry: number, rot: number, startAngle: number, endAngle: number, counterclockwise?: boolean): void;
        addPath(path: Path2D, transform?: DOMMatrixReadOnly | DOMMatrix2DInit): void;
    }

    export class ImageData {
        constructor(sw: number, sh: number);
        constructor(data: Uint8ClampedArray, sw: number, sh?: number);
        readonly data: Uint8ClampedArray;
        readonly width: number;
        readonly height: number;
        readonly colorSpace: string;
    }

    export class CanvasGradient {
        addColorStop(offset: number, color: string): void;
    }

    export class CanvasPattern {
        setTransform(transform?: DOMMatrixReadOnly | DOMMatrix2DInit): void;
    }

    export class TextMetrics {
        readonly width: number;
        readonly actualBoundingBoxLeft: number;
        readonly actualBoundingBoxRight: number;
        readonly actualBoundingBoxAscent: number;
        readonly actualBoundingBoxDescent: number;
        readonly fontBoundingBoxAscent: number;
        readonly fontBoundingBoxDescent: number;
        readonly emHeightAscent: number;
        readonly emHeightDescent: number;
        readonly alphabeticBaseline: number;
        readonly hangingBaseline: number;
        readonly ideographicBaseline: number;
    }

    export class ImageBitmap {
        readonly width: number;
        readonly height: number;
        close(): void;
    }

    export class FontFace {
        constructor(family: string, source: ArrayBuffer | ArrayBufferView | string);
        readonly family: string;
        readonly weight: string;
        readonly style: string;
        readonly status: string;
        load(): Promise<FontFace>;
    }

    export class FontFaceSet {
        add(font: FontFace): this;
        check(font: string, text?: string): boolean;
        load(font: string, text?: string): Promise<FontFace[]>;
        readonly ready: Promise<FontFaceSet>;
    }

    export type CanvasImageSource = OffscreenCanvas | ImageBitmap | ImageData;

    export interface Context2DAttributes {
        alpha?: boolean;
        willReadFrequently?: boolean;
        colorSpace?: string;
        desynchronized?: boolean;
    }

    export interface ConvertToBlobOptions {
        type?: "image/png" | "image/jpeg" | "image/webp" | string;
        quality?: number;
    }

    export class OffscreenCanvasRenderingContext2D {
        readonly canvas: OffscreenCanvas;
        globalAlpha: number;
        globalCompositeOperation: GlobalCompositeOperation;
        fillStyle: string | CanvasGradient | CanvasPattern;
        strokeStyle: string | CanvasGradient | CanvasPattern;
        lineWidth: number;
        lineCap: CanvasLineCap;
        lineJoin: CanvasLineJoin;
        miterLimit: number;
        lineDashOffset: number;
        shadowBlur: number;
        shadowOffsetX: number;
        shadowOffsetY: number;
        shadowColor: string;
        imageSmoothingEnabled: boolean;
        imageSmoothingQuality: ImageSmoothingQuality;
        font: string;
        textAlign: CanvasTextAlign;
        textBaseline: CanvasTextBaseline;
        direction: CanvasDirection;
        filter: string;
        letterSpacing: string;
        wordSpacing: string;
        save(): void;
        restore(): void;
        reset(): void;
        getContextAttributes(): Context2DAttributes;
        scale(x: number, y: number): void;
        rotate(angle: number): void;
        translate(x: number, y: number): void;
        transform(a: number, b: number, c: number, d: number, e: number, f: number): void;
        setTransform(a: number, b: number, c: number, d: number, e: number, f: number): void;
        setTransform(transform?: DOMMatrixReadOnly | DOMMatrix2DInit): void;
        getTransform(): DOMMatrix;
        resetTransform(): void;
        clearRect(x: number, y: number, w: number, h: number): void;
        fillRect(x: number, y: number, w: number, h: number): void;
        strokeRect(x: number, y: number, w: number, h: number): void;
        beginPath(): void;
        moveTo(x: number, y: number): void;
        lineTo(x: number, y: number): void;
        quadraticCurveTo(cpx: number, cpy: number, x: number, y: number): void;
        bezierCurveTo(cp1x: number, cp1y: number, cp2x: number, cp2y: number, x: number, y: number): void;
        closePath(): void;
        rect(x: number, y: number, w: number, h: number): void;
        roundRect(x: number, y: number, w: number, h: number, radii?: number | number[]): void;
        arc(x: number, y: number, radius: number, startAngle: number, endAngle: number, counterclockwise?: boolean): void;
        arcTo(x1: number, y1: number, x2: number, y2: number, radius: number): void;
        ellipse(x: number, y: number, rx: number, ry: number, rot: number, startAngle: number, endAngle: number, counterclockwise?: boolean): void;
        fill(fillRule?: CanvasFillRule): void;
        fill(path: Path2D, fillRule?: CanvasFillRule): void;
        stroke(path?: Path2D): void;
        clip(fillRule?: CanvasFillRule): void;
        clip(path: Path2D, fillRule?: CanvasFillRule): void;
        isPointInPath(x: number, y: number, fillRule?: CanvasFillRule): boolean;
        isPointInPath(path: Path2D, x: number, y: number, fillRule?: CanvasFillRule): boolean;
        isPointInStroke(x: number, y: number): boolean;
        isPointInStroke(path: Path2D, x: number, y: number): boolean;
        createLinearGradient(x0: number, y0: number, x1: number, y1: number): CanvasGradient;
        createRadialGradient(x0: number, y0: number, r0: number, x1: number, y1: number, r1: number): CanvasGradient;
        createConicGradient(startAngle: number, x: number, y: number): CanvasGradient;
        createPattern(image: CanvasImageSource, repetition: string | null): CanvasPattern | null;
        drawImage(image: CanvasImageSource, dx: number, dy: number): void;
        drawImage(image: CanvasImageSource, dx: number, dy: number, dw: number, dh: number): void;
        drawImage(image: CanvasImageSource, sx: number, sy: number, sw: number, sh: number, dx: number, dy: number, dw: number, dh: number): void;
        createImageData(sw: number, sh: number): ImageData;
        createImageData(imagedata: ImageData): ImageData;
        getImageData(sx: number, sy: number, sw: number, sh: number): ImageData;
        putImageData(imagedata: ImageData, dx: number, dy: number, dirtyX?: number, dirtyY?: number, dirtyWidth?: number, dirtyHeight?: number): void;
        fillText(text: string, x: number, y: number, maxWidth?: number): void;
        strokeText(text: string, x: number, y: number, maxWidth?: number): void;
        measureText(text: string): TextMetrics;
        setLineDash(segments: number[]): void;
        getLineDash(): number[];
    }

    export class OffscreenCanvas {
        constructor(width: number, height: number);
        width: number;
        height: number;
        getContext(contextId: "2d", options?: Context2DAttributes): OffscreenCanvasRenderingContext2D | null;
        convertToBlob(options?: ConvertToBlobOptions): Promise<Blob>;
        transferToImageBitmap(): ImageBitmap;
        /** Non-standard node-canvas compatibility helper: encodes canvas as PNG/JPEG/WebP/raw bytes. */
        toBuffer(mimeType?: string, options?: { quality?: number }): Uint8Array;
        /** Non-standard node-canvas compatibility helper: encodes canvas as a base64 data URL. */
        toDataURL(mimeType?: string, quality?: number): string;
    }

    export interface CreateImageBitmapOptions {
        imageOrientation?: "from-image" | "flipY";
        premultiplyAlpha?: "none" | "premultiply" | "default";
        colorSpaceConversion?: "none" | "default";
        resizeWidth?: number;
        resizeHeight?: number;
        resizeQuality?: "pixelated" | "low" | "medium" | "high";
    }

    /** Decode or snapshot an image source into an ImageBitmap. */
    export function createImageBitmap(source: CanvasImageSource | Uint8Array, options?: CreateImageBitmapOptions): Promise<ImageBitmap>;
    export const fonts: FontFaceSet;

    /** Non-standard node-canvas compatibility helper: creates an OffscreenCanvas. */
    export function createCanvas(width: number, height: number): OffscreenCanvas;
    /** Non-standard node-canvas compatibility helper: loads an image file or bytes into an ImageBitmap. */
    export function loadImage(source: string | Uint8Array): Promise<ImageBitmap>;
    /** Non-standard node-canvas compatibility helper: registers a TrueType font file under a family name. */
    export function registerFont(path: string, options: { family: string; weight?: string; style?: string }): void;
}
