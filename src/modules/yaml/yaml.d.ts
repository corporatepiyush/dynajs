/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:yaml
/** dyna:yaml — YAML 1.2 core schema: Parse, ParseAll, lazy ParseStream, Stringify; anchors and aliases are refused by name, never expanded. */
declare module "dyna:yaml" {
    /** Parse options; a non-object bag, an unknown key or a non-boolean bigint is a TypeError. */
    interface YAMLParseOptions {
        /** 1..128; lowers the nesting cap. */
        maxDepth?: number;
        /** "core" accepted; "full" refused by name. */
        schema?: "core" | "full";
        /** Default false: a core int (decimal, 0x, 0o) is a Number rounded like JSON.parse past +-(2^53-1) (owner decision D8); true: exact BigInt.
         *  A digit run over 4096 characters stays a plain string in both modes. */
        bigint?: boolean;
    }
    /** Stringify options. */
    interface YAMLStringifyOptions {
        /** 1..10, default 2. */
        indent?: number;
        /** > 0 folds long strings losslessly; 0 = never. */
        width?: number;
        /** Orders keys bytewise. */
        sortKeys?: boolean;
        /** Emits `[a, b]` flow collections. */
        flow?: boolean;
    }
    /** Parses exactly one document; a leading BOM is skipped and NUL is kept. */
    function Parse(text: string, opts?: YAMLParseOptions): unknown;
    /** Parses every `---`-separated document into an array. */
    function ParseAll(text: string, opts?: YAMLParseOptions): unknown[];
    /** Functions as JSON.stringify (property omitted, null in arrays/top; source never written); BigInt is a plain int (`-5n` -> `-5`, round-trips
     *  with bigint up to 4096 chars); int-like strings are quoted; Numbers past +-(2^53-1) get `.0`, -0 is `-0.0` (both round-trip). */
    function Stringify(value: unknown, opts?: YAMLStringifyOptions): string;
    /** Lazy SYNC iterator over `---`-separated documents, one alive at a time; an error names its document and line and ends the iterator. */
    function ParseStream(text: string, opts?: YAMLParseOptions): Iterator<unknown>;
}
