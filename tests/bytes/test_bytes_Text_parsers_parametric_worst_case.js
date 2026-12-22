// covers: contract dyna:bytes.Text -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, TEXT, cat, enc, rbytes } from "../lib/grammar.js";
import { Text } from "dyna:bytes";

const t = suite("bytes-parsers-worst-case-Text");

// input grammars
const charsets = (r) => r.pick([() => enc(TEXT(r, 40)), () => cat([0xef, 0xbb, 0xbf], rbytes(r, r.int(20))), () => cat([0xff, 0xfe], rbytes(r, r.int(20))), () => cat([0xfe, 0xff], rbytes(r, r.int(20))), () => rbytes(r, r.int(64))])();

parserCase(t, "bytes.Text.decode", "bytes", sanScale(10000, 1000), 1000, charsets, (v) => Text.decode(v, "windows-1252"));

await t.run();
