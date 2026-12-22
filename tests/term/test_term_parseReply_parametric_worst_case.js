// covers: contract dyna:term.* -- dyna:term.parseReply: parsers on generated valid, damaged and unstructured input, bui
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, NUM, TEXT, join, u } from "../lib/grammar.js";
import { vtparse, keys, image } from "dyna:term";

const t = suite("term-parsers-worst-case-parseReply");

// input grammars
const ansi = (r) => join(r, r.int(12), () => r.pick(["\x1b[", "\x1b]", "\x1bP", "\x1b_", "\x1bO", "\x1b", "0;", "38;5;", "1;2;3", ":", "m", "H", "J", "~", "u", "<", "?25h", "\x07", "\x1b\\", "\x9b", "\x18", "\x1a", "a", "é", "😀", "\r\n", NUM(r), "9".repeat(r.int(30)), ";".repeat(r.int(40)), TEXT(r, 4)]), "");

parserCase(t, "term.parseReply", "text", sanScale(3000, 300), 1000, ansi, (v) => image.parseReply(v));

await t.run();
