// covers: dyna:nlp.Tokenizer.fromJSON
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:nlp";

await damaged(suite("nlp-tokenizer-from-json-damage-worst-case"), (u) => M.Tokenizer.fromJSON(u).close(), new TextEncoder().encode(JSON.stringify({ model: { type: "BPE", vocab: { a: 0, b: 1, ab: 2, "[UNK]": 3 }, merges: ["a b"], unk_token: "[UNK]" }, pre_tokenizer: { type: "ByteLevel" } })), { name: "Tokenizer.fromJSON" });
