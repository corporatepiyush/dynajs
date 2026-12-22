/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:lexparse
/** dyna:lexparse -- a DFA Lexer and a PEG/Pratt Parser building a dyna:mmapds SyntaxTree. */
declare module "dyna:lexparse" {
    /** One token rule. pattern is a byte regex: literals, . [a-z] [^x] \\d \\w \\s \\xHH, (...) (?:...), |, * + ?, {n} {n,} {n,m}; no anchors. skip drops the token, ignoreCase folds ASCII. */
    interface LexerRule {
        name: string;
        pattern: string;
        skip?: boolean;
        ignoreCase?: boolean;
    }

    /** Token columns, one entry per token; offsets are UTF-8 byte offsets and ends are exclusive. */
    interface LexerTokens {
        count: number;
        /** Rule index per token, or Lexer.ERROR for a run of bytes no rule matched. */
        kinds: Uint16Array;
        starts: Uint32Array;
        ends: Uint32Array;
        /** Number of ERROR tokens. */
        errors: number;
    }

    /** Compiled DFA lexer: longest match wins, ties go to the earlier rule; patterns that can match empty are a RangeError. */
    class Lexer {
        /** Kind of an unmatched run. */
        static readonly ERROR: 65535;
        /** 1..4096 rules; RangeError when the DFA needs more than maxStates (default 65535, at most 1048576) or 2^26 table cells. */
        constructor(rules: LexerRule[], options?: { maxStates?: number });
        readonly stateCount: number;
        /** Distinct byte classes the table is indexed by. */
        readonly classCount: number;
        readonly ruleCount: number;
        /** Rule names, by kind. */
        readonly names: string[];
        /** Input: a string (UTF-8), ArrayBuffer or typed array, under 2^32 - 1 bytes. strict throws a SyntaxError with .offset at the first unmatched byte. */
        tokenize(input: string | ArrayBuffer | ArrayBufferView, options?: { strict?: boolean }): LexerTokens;
    }

    /** Parser limits: maxDepth rule nesting (default 256, at most 2048), maxSteps expression evaluations (default 5e7), maxNodes tree nodes (default 2^24); start names the first rule tried (default the first rule). */
    interface ParserOptions {
        start?: string;
        maxDepth?: number;
        maxSteps?: number;
        maxNodes?: number;
    }

    /** What Parser.parse returns: the SyntaxTree plus the token columns its spans index. */
    interface ParseResult {
        /** Node kinds are the non-inline rule names (a pratt rule's operator nodes too), then the lexer rule names; a node's tok..tokEnd is a token index range. */
        tree: import("dyna:mmapds").SyntaxTree;
        tokens: LexerTokens;
    }

    /**
     * PEG over lexer tokens, built into a SyntaxTree. Grammar: `name <- expr` rules; "text" a token with that text; TokenName a lexer rule; RuleName; e e; e / e; e* e+ e?; &e !e; ~e matches but emits no nodes; (e); . any token; # comments.
     * A rule named _x emits no node of its own. `pratt Atom { infix left|right N "op" ...; prefix N "op" ...; postfix N Rule }` parses operators by precedence 1..1000 (higher binds tighter) with nodes named after the pratt rule. Left recursion and repeating something that can match nothing are RangeErrors.
     */
    class Parser {
        constructor(grammar: string, lexer: Lexer, options?: ParserOptions);
        readonly lexer: Lexer;
        /** Rule names in definition order. */
        readonly rules: string[];
        /** Lexes then parses the whole input. A SyntaxError carries .offset (byte), .token (index) and .expected (names at the furthest failure); limits throw RangeError. */
        parse(input: string | ArrayBuffer | ArrayBufferView): ParseResult;
    }
}
