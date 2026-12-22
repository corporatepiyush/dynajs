// covers: dyna:nlp.Tokenizer.fromTiktoken
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:nlp";

const VOCAB = () => Array.from({ length: 256 }, (_, i) => new Uint8Array([i]).toBase64() + " " + i).join("\n") + "\n";

await damaged(suite("nlp-tokenizer-from-tiktoken-damage-worst-case"), (u) => M.Tokenizer.fromTiktoken(u).close(), new TextEncoder().encode(VOCAB()), { name: "Tokenizer.fromTiktoken" });
