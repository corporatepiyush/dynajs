/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:args
/** dyna:args — command-line parsing from a declarative spec: typed options, subcommands, wrapped help, man page, bash/zsh/fish completion.
 *  Pure sync, no I/O; limits: 2^21 argv entries of 1 MiB, 65536 options and commands, 16 nesting levels, 256 positionals. */
declare module "dyna:args" {
    /** "list" holds `item` values, "count" counts repeats (-vvv), "int" is a safe integer, "float" a finite decimal (no NaN, hex, Infinity). */
    type ArgType = "string" | "int" | "float" | "bool" | "enum" | "count" | "list" | "path";
    /** One option. Value sources in order: command line, `env` variable (empty counts as unset), config, `default`; the first present wins. */
    interface OptionSpec {
        /** Long name [A-Za-z0-9][A-Za-z0-9_.+-]* (at most 128 bytes) and the key in `options`; unique along the command chain. */
        name: string;
        /** One ASCII letter or digit; -abc clusters, -n5 and -n 5 take the rest or the next argument as the value, as in GNU getopt. */
        short?: string;
        /** Extra long names, same charset as `name`. */
        aliases?: string[];
        /** Default "bool": --x sets true, --x=false|no|off|0 sets false, --no-x negates when `negatable`. */
        type?: ArgType;
        /** Item type of a "list" (string, int, float, enum or path; default string). */
        item?: "string" | "int" | "float" | "enum" | "path";
        /** Allowed values of an enum (non-empty words without whitespace, at most 4096); an unknown value suggests the closest. */
        choices?: string[];
        /** Inclusive bounds of an int (default ±(2^53-1)) or float; out of range is a usage error. */
        min?: number;
        max?: number;
        /** Value name shown as <PLACEHOLDER> (default: the upper-cased name). */
        placeholder?: string;
        /** Help text (UTF-8, LF breaks paragraphs, at most 64 KiB). */
        description?: string;
        /** Used when no other source sets the option; a string, number, boolean or (list) array, validated like a command-line value. */
        default?: string | number | boolean | (string | number | boolean)[];
        /** Environment variable [A-Za-z_][A-Za-z0-9_]* read when the flag is absent. */
        env?: string;
        /** Missing in every source is a usage error; refused with `default` or `global`. */
        required?: boolean;
        /** Omitted from help, man page and completions, still parsed. */
        hidden?: boolean;
        /** Shown in help as [deprecated: text]; true uses a standard text. */
        deprecated?: string | boolean;
        /** Also valid in every subcommand below the command that declares it. */
        global?: boolean;
        /** Help section title for this option. */
        heading?: string;
        /** Option names (this command or a parent) that must not be given with this one (command line, env or config only). */
        conflicts?: string[];
        /** Option names that must be given when this one is. */
        requires?: string[];
        /** Bool only: accepts --no-name (default false). */
        negatable?: boolean;
        /** Value used for a bare --name or -n (no argument is consumed); --name=value still sets one. */
        implicit?: string | number | boolean;
        /** A scalar given twice: "last" wins (default) or "error" is a usage error. */
        repeat?: "last" | "error";
        /** List only: one ASCII punctuation character (not '-') that splits a value into items; repeats append. */
        delimiter?: string;
        /** false: the option is never read from `config`. */
        config?: boolean;
    }
    /** One positional argument, taken in order; a required one cannot follow an optional one and a variadic one is last. */
    interface PositionalSpec {
        name: string;
        description?: string;
        placeholder?: string;
        /** string, int, float, enum or path (default string). */
        type?: "string" | "int" | "float" | "enum" | "path";
        choices?: string[];
        min?: number;
        max?: number;
        required?: boolean;
        /** Collects every remaining argument into an array. */
        variadic?: boolean;
        default?: string | number | boolean | (string | number | boolean)[];
        hidden?: boolean;
    }
    /** A constraint over option names of one command; counts command line, env and config sources, not defaults. */
    interface GroupSpec {
        options: string[];
        /** At least one must be given. */
        required?: boolean;
        /** At most one may be given. */
        exclusive?: boolean;
    }
    /** A command and, recursively, its subcommands; a command with subcommands has no positionals.
     *  The root needs `name` ("" allowed, shown as "program"); subcommand names must be non-empty. */
    interface CommandSpec {
        name: string;
        description?: string;
        /** Text printed after the sections of the help. */
        epilog?: string;
        /** Enables -V/--version on the root. */
        version?: string;
        options?: OptionSpec[];
        positionals?: PositionalSpec[];
        commands?: CommandSpec[];
        groups?: GroupSpec[];
        aliases?: string[];
        hidden?: boolean;
        /** Help section title in the parent's command list (default "Commands"). */
        heading?: string;
        /** Unknown options are collected in `unknown` instead of refused. */
        allowUnknown?: boolean;
        /** false removes -h/--help and the `help` subcommand (default true). */
        help?: boolean;
        /** false lets a command with subcommands run without one (default true). */
        commandRequired?: boolean;
        /** The first positional ends option parsing (POSIXLY_CORRECT). */
        posix?: boolean;
    }
    type Source = "cli" | "env" | "config" | "default";
    /** Result of a parse. */
    interface ParseResult {
        /** "help" and "version" stop at the flag; `options` and `positionals` are then empty and `command` names the help target. */
        action: "run" | "help" | "version";
        /** Subcommand names from the root, [] for the root. */
        command: string[];
        /** Value by option name along the command chain; bool (false) and count (0) are always present, others only when a source set them. */
        options: Record<string, unknown>;
        /** Value by positional name (an array when variadic), present when given or defaulted. */
        positionals: Record<string, unknown>;
        /** Unknown options kept verbatim when `allowUnknown` is set. */
        unknown: string[];
        /** Count of positional values before a "--" terminator, -1 without one. */
        dashdash: number;
        /** Where each entry of `options` came from. */
        sources: Record<string, Source>;
    }
    /** Options of `parse`. */
    interface ParseOptions {
        /** Environment lookup table (own string properties only); default the process environment. */
        env?: Record<string, string | undefined>;
        /** Config values by option name; a subcommand's options are looked up in the nested object named after the command path. */
        config?: Record<string, unknown>;
        /** Accept an unambiguous --prefix of a long name (default false). */
        abbrev?: boolean;
        /** Stop option parsing at the first positional. */
        posix?: boolean;
    }
    /** Options of help, usage, man and formatError. */
    interface TextOptions {
        /** Columns, an integer 1..1e9 clamped to 20..1000 (display width, UAX #11; RangeError otherwise); default 80. */
        width?: number;
        /** Subcommand path to describe, default the root; an unknown name is a RangeError. */
        command?: string[];
        /** man only: text of the .TH date field, default ""; at most 64 bytes (RangeError), no control bytes (TypeError). */
        date?: string;
    }
    /** A usage error (exit status 2): `message` includes a "did you mean" hint when one is close. */
    class ArgsError extends Error {
        /** unknown-option, ambiguous-option, unknown-command, missing-command, missing-value, unexpected-value, invalid-value, out-of-range,
         *  invalid-choice, repeated, missing-option, missing-argument, unexpected-argument, conflict, requires, group. */
        code: string;
        /** Always 2. */
        exitCode: 2;
        /** Subcommand path in effect. */
        command: string[];
        /** The offending token, control bytes escaped as \xNN. */
        subject: string;
        /** Up to three closest names. */
        suggestions: string[];
    }
    /** 0, and 2 for a usage error. */
    const EXIT_OK: 0;
    const EXIT_USAGE: 2;
    /** An immutable parser built from a spec; a bad spec throws TypeError (RangeError past a limit) naming the path. */
    class Command {
        constructor(spec: CommandSpec);
        readonly name: string;
        readonly version: string | undefined;
        /** argv defaults to scriptArgs.slice(1), strings without NUL. Throws ArgsError (usage), RangeError (limits), TypeError (bad arguments);
         *  env and config values are read with getters. */
        parse(argv?: string[], options?: ParseOptions): ParseResult;
        /** Help text wrapped to the width; ends with a newline. */
        help(options?: TextOptions): string;
        /** The "Usage:" line only. */
        usage(options?: TextOptions): string;
        /** A roff man page (an) for the command; deterministic, non-ASCII as \[uXXXX]. */
        man(options?: TextOptions): string;
        /** A completion script; names and choices are shell-quoted. name defaults to the root name. */
        completion(shell: "bash" | "zsh" | "fish", options?: { name?: string }): string;
        /** "error: …", the usage line and a --help hint for an ArgsError of this command. */
        formatError(err: ArgsError, options?: TextOptions): string;
    }
}
