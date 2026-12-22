//@dts-block dyna:pdf
declare module "dyna:pdf" {
    /** RGB color as `#rrggbb` hex string or `[r, g, b]` in `0..1`. */
    export type PDFColor = string | readonly [number, number, number];

    /** Page size preset or explicit dimensions in PDF points (`1 pt = 1/72 in`). */
    export type PDFPageSize = "A4" | "Letter" | "Legal" | { width?: number; height?: number };

    /** Options for `new PDFDocument(opts?)`. */
    export interface PDFDocumentOptions {
        compress?: boolean;
        title?: string;
        author?: string;
        subject?: string;
        keywords?: string;
        creator?: string;
        producer?: string;
    }

    /** Options for `PDFPage.drawText`. */
    export interface PDFTextOptions {
        font?: string;
        size?: number;
        color?: PDFColor;
        rotate?: number;
    }

    /** Options for `PDFPage.drawLine`. */
    export interface PDFLineOptions {
        color?: PDFColor;
        width?: number;
    }

    /** Options for `PDFPage.drawRect` and `PDFPage.drawCircle`. */
    export interface PDFShapeOptions {
        fill?: PDFColor;
        stroke?: PDFColor;
        lineWidth?: number;
    }

    /** Options for `PDFPage.addFormField`. */
    export interface PDFFormFieldOptions {
        value?: string;
        checked?: boolean;
    }

    /** Document metadata read from `/Info`. */
    export interface PDFMetadata {
        title?: string;
        author?: string;
        subject?: string;
        keywords?: string;
        creator?: string;
        producer?: string;
    }

    /** Bookmark entry read from `/Outlines`. */
    export interface PDFBookmark {
        title: string;
        pageIndex: number;
    }

    /** AcroForm field entry read from `/AcroForm`. */
    export interface PDFFormField {
        name: string;
        type: "text" | "checkbox";
        value: string;
        checked: boolean;
    }

    /** Single writable PDF page belonging to a `PDFDocument`. */
    export interface PDFPage {
        drawText(text: string, x: number, y: number, opts?: PDFTextOptions): void;
        drawLine(x1: number, y1: number, x2: number, y2: number, opts?: PDFLineOptions): void;
        drawRect(x: number, y: number, w: number, h: number, opts?: PDFShapeOptions): void;
        drawCircle(cx: number, cy: number, r: number, opts?: PDFShapeOptions): void;
        drawImage(imageId: number, x: number, y: number, w: number, h: number): void;
        addLink(x: number, y: number, w: number, h: number, url: string): void;
        addFormField(name: string, type: "text" | "checkbox", x: number, y: number, w: number, h: number, opts?: PDFFormFieldOptions): void;
    }

    /** Native C17 PDF 1.7 writer supporting FlateDecode streams, vector ops, JPEG/RGBA XObjects, TrueType fonts, links, bookmarks, and AcroForm fields. */
    export class PDFDocument implements DynResource {
        constructor(opts?: PDFDocumentOptions);
        readonly closed: boolean;
        readonly pageCount: number;
        addPage(size?: PDFPageSize): PDFPage;
        embedJPEG(bytes: ByteSource, width: number, height: number): number;
        embedRGBA(rgba: ByteSource, width: number, height: number): number;
        embedFont(name: string, ttfBytes: ByteSource): number;
        addBookmark(title: string, pageIndex: number, y?: number): void;
        save(): Promise<Uint8Array>;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Native C17 PDF parser and extractor supporting xref recovery, FlateDecode streams, metadata, bookmarks, AcroForm fields, and text extraction. */
    export class PDFReader implements DynResource {
        constructor(bytes: ByteSource);
        readonly closed: boolean;
        readonly pageCount: number;
        readonly metadata: PDFMetadata;
        readonly bookmarks: PDFBookmark[];
        readonly fields: PDFFormField[];
        pageSize(pageIndex: number): { width: number; height: number };
        extractText(): Promise<string[]>;
        extractText(pageIndex: number): Promise<string>;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Merge multiple PDF documents into a single PDF byte buffer. */
    export function mergePDFs(docs: ReadonlyArray<ByteSource>): Promise<Uint8Array>;

    /** Extract a subset (or reordered list) of 0-based page indices into a new PDF byte buffer. */
    export function extractPages(pdfBytes: ByteSource, pageIndices: readonly number[]): Promise<Uint8Array>;
}
