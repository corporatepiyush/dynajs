// covers: dyna:nlp.minHash
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nlp";

const TEXT = "the quick brown fox jumps over the lazy dog, é漢 again";

await hostile(suite("nlp-min-hash-args-worst-case"), M.minHash, () => [TEXT, { numHashes: 16 }]);
