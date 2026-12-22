// covers: contract dyna:term.* -- dyna:term.Decoder: parsers on generated valid, damaged and unstructured input, built
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, NUM, TEXT, join, u } from "../lib/grammar.js";
import { vtparse, keys, image } from "dyna:term";

const t = suite("term-parsers-worst-case-Decoder");

// input grammars
const ansi = (r) => join(r, r.int(12), () => r.pick(["\x1b[", "\x1b]", "\x1bP", "\x1b_", "\x1bO", "\x1b", "0;", "38;5;", "1;2;3", ":", "m", "H", "J", "~", "u", "<", "?25h", "\x07", "\x1b\\", "\x9b", "\x18", "\x1a", "a", "é", "😀", "\r\n", NUM(r), "9".repeat(r.int(30)), ";".repeat(r.int(40)), TEXT(r, 4)]), "");

parserCase(t, "term.Decoder.feed", "text", sanScale(10000, 1000), 1000, ansi, (v) => new keys.Decoder().feed(v));

await t.run();
