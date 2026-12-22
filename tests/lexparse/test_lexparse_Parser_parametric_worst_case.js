// covers: contract dyna:lexparse.Parser -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, TEXT, join } from "../lib/grammar.js";
import { Lexer, Parser } from "dyna:lexparse";

const t = suite("lexparse-parsers-worst-case-Parser");
const lexer = new Lexer([{ name: "ws", pattern: "\\s+", skip: true }, { name: "num", pattern: "\\d+" }, { name: "word", pattern: "[a-z_][a-z0-9_]*" }, { name: "punct", pattern: "[-+*/=(){};,]" }]);
const parser = new Parser('file <- stmt*\nstmt <- word "=" expr ";" / expr ";"?\nexpr <- term (("+" / "-" / "*" / "/") term)*\nterm <- num / word / "(" expr ")"', lexer);

// input grammars
const lexText = (r) => join(r, r.int(30), () => r.pick(["a", "if", "else", "x1", "_", "123", "1.5", "\"s\"", "\"", "'c'", "//c\n", "/*", "*/", "+", "++", "==", "=", "(", ")", "{", "}", ";", ",", " ", "\n", TEXT(r, 3)]), r.pick(["", " "]));

parserCase(t, "lexparse.Parser.parse", "text", sanScale(30000, 3000), 1000, lexText, (v) => parser.parse(v));

await t.run();
