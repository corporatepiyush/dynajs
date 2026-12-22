/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:json
/** dyna:json — JSON editing: Pointer (RFC 6901) addressing, Patch (RFC 6902) with copy-on-write, buffered NDJSON. */
declare module "dyna:json" {
    /** NDJSON values of a ReadableStream or read(buf) source (dyna:file lines() rules): blank lines skipped; a malformed line rejects with its 1-based
     *  number and iteration can resume after it. batch yields arrays; values before a bad line arrive first. */
    function ndjson(src: import("dyna:file").LineSource | ReadableStream<BufferSource | string>, opts?: { batch?: false }): AsyncIterableIterator<unknown>;
    function ndjson(src: import("dyna:file").LineSource | ReadableStream<BufferSource | string>, opts: { batch: true }): AsyncIterableIterator<unknown[]>;
    // Neighbours: stable stringify (RFC 8785), JSON5 and JSONPath live in dyna:encoding; streaming NDJSON is ndjson() here.

    /** RFC 6901 JSON Pointer. */
    namespace Pointer {
        /** Walks pointer; missing members and out-of-range indices throw. */
        function get<T = unknown>(doc: unknown, pointer: string): T;
        /** Same walk; a missing target returns false. Bad syntax, a non-numeric or leading-zero array token included, still throws. */
        function has(doc: unknown, pointer: string): boolean;
        /** Mutates doc in place (RFC 6902 add semantics) and returns it. */
        function set<T>(doc: T, pointer: string, value: unknown): T;
        /** Mutates doc in place and returns it. */
        function remove<T>(doc: T, pointer: string): T;
        /** ~ -> ~0 and / -> ~1. */
        function escape(token: string): string;
        /** Reverses escape; throws on a `~` not followed by 0 or 1. */
        function unescape(token: string): string;
    }

    /** One RFC 6902 operation. */
    type JsonPatchOp = { op: "add" | "replace" | "test"; path: string; value: unknown } | { op: "remove"; path: string } | { op: "move" | "copy"; from: string; path: string };
    /** RFC 6902 JSON Patch. */
    const Patch: {
        /** Runs the six RFC 6902 ops on a PRIVATE deep copy of plain data; non-plain values (Date/RegExp/Map/TypedArray) are shared by reference and the input is never written. */
        apply(doc: unknown, ops: JsonPatchOp[]): unknown;
    };

    /** NDJSON, buffer-at-once (the streaming form is ndjson()); lines split on LF with one trailing CR stripped; blank lines are skipped. */
    namespace Ndjson {
        /** Parses every non-blank line; a malformed one throws SyntaxError naming its 1-based line number in the text. */
        function parse(text: string): JSONValue[];
        /** One compact JSON document per line with a trailing newline; an item with no JSON form throws TypeError naming its index. */
        function stringify(items: unknown[]): string;
    }
}
