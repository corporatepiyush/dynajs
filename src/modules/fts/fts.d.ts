/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:fts
/** dyna:fts — full-text search: an immutable sorted term dictionary (minimal FST) and a multi-field BM25 Index on
 *  immutable segments with compressed postings, Block-Max WAND, boolean/prefix/fuzzy queries, deletes and merges. */
declare module "dyna:fts" {
    /** [term, value]: a value is a safe non-negative integer or a bigint below 2^64; large ones read back as bigint. */
    type TermEntry = [term: string, value: number | bigint];
    /** An immutable dictionary; make one with build() or open(). Methods throw TypeError after close(). */
    class TermDictionary {
        private constructor();
        /** Builds from up to 2^28 entries (over 512, or 16 KiB of terms: off the JS thread). A term is at most 65535 bytes;
         *  a duplicate term or a lone surrogate rejects with TypeError, a bad value or length with RangeError. */
        static build(entries: TermEntry[]): Promise<TermDictionary>;
        /** Copies and fully validates serialize() bytes (over 16 KiB: off the JS thread); SyntaxError when invalid. */
        static open(bytes: Uint8Array | ArrayBuffer): Promise<TermDictionary>;
        /** The value stored for `term`, or undefined. */
        get(term: string): number | bigint | undefined;
        /** Whether `term` is stored. */
        has(term: string): boolean;
        /** Terms starting with `prefix` (compared as UTF-8 bytes), in byte order. limit 0..2^24, default 10. */
        prefix(prefix: string, opts?: { limit?: number }): TermEntry[];
        /** [term, value, distance] within maxEdits (0..2, default 2) code points, nearest first, then byte order.
         *  transpositions (default true) counts an adjacent swap as one edit; limit 0..2^24, default 10. A lone surrogate throws. */
        fuzzy(query: string, opts?: { maxEdits?: number; transpositions?: boolean; limit?: number }): [string, number | bigint, number][];
        /** The number of terms. */
        readonly size: number;
        /** The dictionary image: portable bytes that open() accepts. */
        serialize(): Uint8Array;
        /** Releases the image; a second call does nothing. */
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
        /** True after close(). */
        readonly closed: boolean;
    }

    /** Schema entry for one indexed text field. weight must be finite and positive (default 1). */
    type IndexFieldDef = { weight?: number };
    /** Field map for an Index (1..64 fields; field name "id" is reserved). */
    type IndexSchema = Record<string, IndexFieldDef>;
    /** BM25 defaults for an Index: k1 in 0..100 (default 1.2), b in 0..1 (default 0.75). */
    type IndexOptions = { k1?: number; b?: number };
    /** A document to add: a well-formed non-empty id plus optional string values for schema fields. */
    type IndexDoc = { id: string } & Record<string, string | undefined>;
    /** Options for Index.search(): limit 0..2^24 (default 10), operator "or"|"and" (default "or"), maxExpansions 1..1024 (default 64). */
    type SearchOptions = {
        limit?: number;
        fields?: string[];
        operator?: "or" | "and";
        k1?: number;
        b?: number;
        maxExpansions?: number;
    };
    /** One ranked search result: external document id and BM25 score. */
    type SearchHit = { id: string; score: number };

    /** Multi-field full-text search index over immutable byte-image segments. Methods throw TypeError after close(). */
    class Index {
        /** Creates an empty index with the given field schema and optional BM25 parameters. */
        constructor(schema: IndexSchema, opts?: IndexOptions);
        /** Copies and fully validates serialize() bytes (over 16 KiB: off the JS thread); SyntaxError when invalid. */
        static open(bytes: Uint8Array | ArrayBuffer): Promise<Index>;
        /** Buffers a document until commit(); replacing any pending doc with the same id. */
        add(doc: IndexDoc): void;
        /** Removes id from pending adds and marks it deleted in committed segments immediately. */
        remove(id: string): void;
        /** Flushes pending documents into a new immutable segment (off the JS thread when large). */
        commit(): Promise<void>;
        /** Compacts all committed segments into one immutable segment, purging deleted docs (off the JS thread when large). */
        merge(): Promise<void>;
        /** Runs a query (AND/OR/NOT, parens, +/-, field:term, prefix*, fuzzy~1/~2, quotes) with BM25 and Block-Max WAND. */
        search(query: string, opts?: SearchOptions): SearchHit[];
        /** Serializes all committed segments into portable bytes that Index.open() accepts. */
        serialize(): Uint8Array;
        /** Live committed document count across all segments. */
        readonly docCount: number;
        /** Number of committed immutable segments. */
        readonly segmentCount: number;
        /** Number of buffered uncommitted documents. */
        readonly pendingCount: number;
        /** Schema field names in definition order. */
        readonly fields: string[];
        /** Releases all segments and buffered documents; a second call does nothing. */
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
        /** True after close(). */
        readonly closed: boolean;
    }
}
