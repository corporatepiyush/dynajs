// covers: contract dyna:audio.decode -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, cat, le, rbytes, u } from "../lib/grammar.js";
import { decode, probe } from "dyna:audio";

const t = suite("audio-parsers-worst-case-decode");

// input grammars
const wav = (r) => { const ch = r.pick([1, 2, 0, 8, 65535]), bits = r.pick([8, 16, 24, 32, 0, 64]), data = rbytes(r, r.int(64)), fmt = cat(le(r.pick([1, 3, 0xfffe, 6, 7, 0]), 2), le(ch, 2), le(r.pick([8000, 44100, 0, 0xffffffff]), 4), le(r.u32(), 4), le(r.int(20), 2), le(bits, 2)); return cat("RIFF", le(r.pick([36 + data.length, 0, 0xffffffff]), 4), "WAVE", "fmt ", le(r.pick([16, 16, 18, 40, 0, 0xffffffff]), 4), fmt, "data", le(r.pick([data.length, data.length + 1, 0xffffffff]), 4), data); };
const aiff = (r) => cat("FORM", u(r.u32() % 100, 4), r.pick(["AIFF", "AIFC"]), "COMM", u(r.pick([18, 0, 22]), 4), u(r.pick([1, 2, 0]), 2), u(r.int(100), 4), u(r.pick([8, 16, 24, 0]), 2), rbytes(r, 10), "SSND", u(r.int(80), 4), rbytes(r, r.int(64)));
const audio = (r) => r.pick([wav, wav, aiff, () => cat("fLaC", [r.pick([0, 0x80])], u(34, 3), rbytes(r, r.int(60))), () => cat("OggS", [0, 2], rbytes(r, 20), [1, 19], "OpusHead", rbytes(r, r.int(20))), () => cat([0xff, 0xfb], rbytes(r, r.int(100))), () => cat("ID3", [4, 0, 0], rbytes(r, r.int(30)))])(r);

parserCase(t, "audio.decode", "bytes", sanScale(10000, 1000), 100, audio, (v) => Promise.all([probe(v), decode(v)]));

await t.run();
