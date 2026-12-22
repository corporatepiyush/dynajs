// covers: contract dyna:nlp.* -- dyna:nlp.fromJSON: parsers on generated valid, damaged and unstructured input, built i
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, TEXT, enc, join, json } from "../lib/grammar.js";
import { Tokenizer } from "dyna:nlp";

const t = suite("nlp-parsers-worst-case-fromJSON");

// input grammars
const tiktoken = (r) => join(r, r.int(12), (i) => r.pick([enc(TEXT(r, 5)).toBase64(), "!!", "", "IQ=="]) + r.pick([" ", "  ", "\t"]) + r.pick([String(r.int(300)), "-1", "x", "4294967296"]), "\n");
const tokenizerJson = (r) => r.pick([json(r), JSON.stringify({ model: { type: r.pick(["BPE", "WordPiece", "Unigram", "x", null]), vocab: r.pick([{ a: 0, "[UNK]": 1, ab: 2 }, {}, { a: -1 }, [["a", 0.5]], 1]), merges: r.pick([["a b"], ["x"], "", undefined]), unk_token: r.pick(["[UNK]", "nope", null]) }, normalizer: r.pick([null, { type: r.pick(["BertNormalizer", "NFC", "Lowercase", "Replace", "x"]) }]), pre_tokenizer: r.pick([null, { type: r.pick(["Whitespace", "BertPreTokenizer", "Metaspace", "Split", "x"]) }]), added_tokens: r.pick([[], [{ id: 9, content: "<s>", special: true }], 1]), post_processor: r.pick([null, { type: "TemplateProcessing", single: 1 }]) })]);

parserCase(t, "nlp.fromJSON", "text", sanScale(3000, 300), 100, tokenizerJson, (v) => Tokenizer.fromJSON(new TextEncoder().encode(v)));

await t.run();
