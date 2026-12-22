/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:html
/** dyna:html — server-side web content: an HTML5 parser into a shared element tree, CSS-selector queries, an allow-list sanitizer, markdown, templates. */
declare module "dyna:html" {
    /** An element node, the SHARED tree shape: htmlParse produces it, dyna:scrape's Extractor and Crawl consume it, dyna:xml uses the same layout. */
    interface HTMLElement {
        name: string;
        attrs: AttrMap;
        children: (string | HTMLElement)[];
    }

    /** Parses HTML into an array of root nodes. */
    function htmlParse(text: string): HTMLElement[];
    /** Serializes a node back to HTML. */
    function htmlStringify(node: HTMLElement): string;
    /** Extracts the visible text of a node or node array. */
    function htmlText(node: HTMLElement | HTMLElement[]): string;
    /** Options of markdownToHTML. */
    interface MarkdownOptions {
        /** Default FALSE: raw HTML is escaped; true is the trusted-input opt-in. */
        allowRawHTML?: boolean;
        /** Default false. Heading id = rendered text minus tags/char refs, ASCII lowercased, space -> "-", non-ASCII and [a-z0-9_-] kept, other ASCII dropped;
         *  repeats get "-1", "-2"... (github-slugger); an empty slug gets no id. */
        headingIds?: boolean;
        /** Default false (CommonMark keeps bare URLs as text). True links GFM bare www., http://, https://, mailto: and email addresses. */
        autolinks?: boolean;
    }
    /** CommonMark 0.31.2 plus GFM tables, ~~strikethrough and "- [x]" task list checkboxes; nesting past 100 is text. Only htmlkit's named entities decode.
     * Link schemes other than http, https, mailto and ftp give an empty URL; padded table cells and reference expansion are bounded by input size. */
    function markdownToHTML(text: string, opts?: MarkdownOptions): string;

    /** A compiled CSS selector over the parsed tree. */
    class Selector {
        constructor(text: string);
        /** Every matching element. */
        all(doc: HTMLElement | HTMLElement[]): HTMLElement[];
        /** The first match, or undefined when none. */
        first(doc: HTMLElement | HTMLElement[]): HTMLElement | undefined;
        /** True when the single node matches (no combinators allowed). */
        matches(node: HTMLElement): boolean;
    }

    /** Allow-list sanitizer; `protocols` maps "tag.attr" to permitted URL schemes. Output is re-escaped, so re-parsing the output introduces no new structure. */
    class Sanitizer {
        /** An allow-list is required; there is no default policy (TypeError). */
        constructor(opts: SanitizerOptions);
        /** Returns the sanitized HTML. */
        clean(html: string): string;
    }

    /** Options of new Sanitizer. */
    interface SanitizerOptions {
        /** Tag -> permitted attribute names (case-insensitive); a non-array value allows the tag with no attributes; non-object: TypeError. */
        allow: Record<string, string[] | true>;
        /** "tag.attr" -> permitted URL schemes. */
        protocols?: Record<string, string[]>;
    }

    /** Rewrites URL-bearing attributes (href, src, srcset candidates, ...) IN PLACE through fn(url, tag, attr); null/undefined keeps the original; returns the count replaced. */
    function rewriteLinks(doc: HTMLElement | HTMLElement[], fn: (url: string, tag: string, attr: string) => unknown): number;

    /** A compiled template; `escape` defaults to TRUE ({escape:false} is the trusted-input opt-in). Caps: 65536 tags, sections 64 deep. */
    class Template {
        constructor(source: string, opts?: { escape?: boolean });
        /** Renders with the data scope; at most 1048576 section elements per render (RangeError, not a hang). */
        render(data?: unknown): string;
    }
}
