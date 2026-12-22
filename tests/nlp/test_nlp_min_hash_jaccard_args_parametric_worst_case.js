// covers: dyna:nlp.minHashJaccard
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nlp";

const TEXT = "the quick brown fox jumps over the lazy dog, é漢 again";
const sig = (s) => M.minHash(s, { numHashes: 16 });

await hostile(suite("nlp-min-hash-jaccard-args-worst-case"), M.minHashJaccard, () => [sig(TEXT), sig(TEXT)]);
