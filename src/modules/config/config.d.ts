/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:config
/** dyna:config — configuration files: TOML 1.0, INI, `.env` (with optional process-environment assignment), front matter. */
declare module "dyna:config" {
    /** A parsed TOML value: integers are Number (BigInt beyond +-(2^53-1) with { bigint: true }), date-times RFC 3339 strings. */
    type TomlValue = string | number | bigint | boolean | TomlValue[] | TomlTable;
    interface TomlTable { [key: string]: TomlValue }
    /** A TOML.stringify input value. */
    type TomlInput = string | number | bigint | boolean | Date | TomlInput[] | { [key: string]: TomlInput };
    /** A TOML.stringify document root. */
    type TomlInputTable = { [key: string]: TomlInput };
    /** A parsed INI value: a string, a key[]= list, or true for a bare key; sections are nested records. */
    type IniValue = string | true | string[];
    interface IniDocument { [key: string]: IniValue | { [key: string]: IniValue } }
    /** An INI.stringify scalar (Date as RFC 3339); null, undefined, BigInt, arrays, functions and keyless non-plain objects (Map) are TypeError. */
    type IniScalar = string | number | boolean | Date;
    /** An INI.stringify input: top-level scalars, then one section per object value (one level). */
    interface IniRecord { [key: string]: IniScalar | { [key: string]: IniScalar } }
    /** TOML 1.0; date-times stay RFC 3339 strings. SyntaxError: a quote run of six or more, or `[[x]]` extending anything but a previous `[[x]]` header. */
    namespace TOML {
        /** Key collisions and leading zeros are refused; a BOM is skipped, NUL in strings kept. Integers round like JSON.parse beyond +-(2^53-1) unless { bigint: true }
         *  (exact BigInt; wider than int64 is a SyntaxError). A non-object options value, an unknown key or a non-boolean bigint is a TypeError. */
        function parse(text: string, opts?: { bigint?: boolean }): TomlTable;
        /** Plain-object root; NaN/Infinity -> nan/inf/-inf, -0 -> -0.0; a BigInt must fit int64; an integer Number beyond +-(2^53-1) is written as a float; Date -> RFC 3339.
         *  @throws {TypeError} on null, undefined (TOML 1.0 has no null literal), a function, a symbol, a typed array, a keyless non-plain object (Map, Set) or an invalid Date. */
        function stringify(value: TomlInputTable): string;
    }
    /** Classic INI reading and writing. */
    namespace INI {
        /** Reads [section] headers, key=value pairs, key[]=v lists, and bare keys as true. */
        function parse(text: string): IniDocument;
        /** Object to INI: top-level scalars, then one [section] per object value; values parse back as strings; deeper nesting, arrays and null are refused. */
        function stringify(record: IniRecord): string;
    }
    /** dotenv grammar .env parsing and loading. */
    namespace Env {
        /** Parses KEY=value records; lines without `=` are skipped. Double-quoted values expand `\n` `\t` `\r` `\0`; a backslash before any other char is dropped
         *  (so stringify() output, NUL included, round-trips). */
        function parse(text: string): EnvMap;
        /** Parses a .env file and assigns it into the process environment. Defaults: assign true, override false, expand false; with expand, values expand in file order.
         *  Caps: file 8 MiB; keys are 1..4096 bytes without `=` or NUL; a NUL in a value is a TypeError, an expansion above 1 MiB a RangeError. */
        function load(path: string, opts?: { assign?: boolean; override?: boolean; expand?: boolean }): EnvMap;
        /** Record to .env text; values must be strings, and those that cannot sit bare are double-quoted with the escapes parse() expands. */
        function stringify(record: EnvMap): string;
    }
    /** Front-matter splitting (YAML/TOML/JSON fences); data stays text. */
    namespace FrontMatter {
        /** Splits at a first-line fence; `data`/`lang` are null when absent. */
        function split(text: string): { data: string | null; body: string; lang: string | null };
    }
}
